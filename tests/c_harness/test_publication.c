#define _XOPEN_SOURCE 700
#include "blood_arm64jit.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <xmmintrin.h>

enum { WORKERS = 4, STEPS = 25000 };
static uint64_t engine;
static _Alignas(4096) uint8_t ram[8192];
static uint8_t permissions[] = {5, 3};
static x64_jit_NativeView view;
static pthread_barrier_t start;

static uint64_t offer(unsigned value) {
    uint32_t words[] = {0xd2800000 | (value << 5), 0xd65f03c0};
    memcpy(ram, words, sizeof words);
    a64_core_GuestState cpu = {0};
    a64_core_CpuLocal local = {0};
    uint64_t jobs[5];
    assert(bloodx86_engine_run_queued(engine, &cpu, &local, ram, sizeof ram,
           (uintptr_t)ram, permissions, 2, (uintptr_t)permissions, 4, jobs, 5) == 1);
    assert(jobs[0] == 1 && cpu.exit_reason == 1 && cpu.x[0] == value);
    return jobs[1];
}

static int publish(uint64_t ticket) {
    return bloodx86_engine_publish(engine, &ticket, 1, ram, sizeof ram, permissions, 2);
}

static void *compile(void *address) {
    assert(!blood_thread_enter());
    assert(bloodx86_compile_ticket(*(uint64_t *)address) == 1);
    blood_thread_leave();
    return NULL;
}

static void test_publication(void) {
    pthread_t compiler;
    uint64_t t = offer(3);
    assert(!pthread_create(&compiler, NULL, compile, &t));
    // Invalidate during compilation even though the bytes are unchanged.
    assert(bloodx86_engine_invalidate(engine) == 1);
    assert(!pthread_join(compiler, NULL));
    assert(publish(t) == 0);
    t = offer(4);
    assert(bloodx86_compile_ticket(t) == 1);
    ram[0] ^= 4;
    assert(!publish(t));
    t = offer(5);
    assert(bloodx86_compile_ticket(t) == 1);
    permissions[0] = 1;
    assert(!publish(t));
    permissions[0] = 5;
    t = offer(6);
    assert(!publish(t)); // cancelled
    t = offer(7);
    assert(bloodx86_compile_ticket(t) == 1);
    assert(publish(t) == 1);
    a64_core_GuestState cpu = {0};
    assert(bloodx86_engine_run_mapped(engine, &cpu, ram, sizeof ram, (uintptr_t)ram,
           permissions, 2, (uintptr_t)permissions, 5) == 1);
    assert(cpu.x[0] == 7 && cpu.exit_reason == 1);
    x64_jit_EngineStats stats;
    assert(bloodx86_engine_stats(engine, &stats) == 1);
    assert(stats.jit_compiles == 1 && stats.interp_blocks == 5 && stats.jit_hits == 1);
}

static void *share(void *unused) {
    (void)unused;
    assert(!blood_thread_enter());
    a64_core_GuestState cpu = {0};
    a64_core_CpuLocal local = {0};
    cpu.x[20] = 4096;
    cpu.x[1] = 1;
    cpu.x[2] = STEPS;
    int rc = pthread_barrier_wait(&start);
    assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    x64_jit_NativeResult result;
    assert(bloodx86_run_snapshot(&view, &cpu, &local, (uintptr_t)ram, permissions, 2,
           (uintptr_t)permissions, STEPS + 1, &result) == STEPS + 1);
    assert(result.blocks == STEPS + 1 && !result.aot && result.chained == STEPS);
    assert(cpu.exit_reason == 1 && !cpu.x[2]);
    blood_thread_leave();
    return NULL;
}

static void test_shared_snapshot(void) {
    assert(bloodx86_engine_invalidate(engine) == 1);
    uint32_t words[] = {0xf8e1029f, 0xf1000442, 0x54ffffc1, 0xd65f03c0};
    memcpy(ram, words, sizeof words);
    a64_core_GuestState cpu = {0};
    cpu.x[20] = 4096;
    cpu.x[2] = 1;
    assert(bloodx86_engine_run_mapped(engine, &cpu, ram, sizeof ram, (uintptr_t)ram,
           permissions, 2, (uintptr_t)permissions, 2) == 2);
    assert(bloodx86_engine_snapshot(engine, &view) == 1);
    assert(!pthread_barrier_init(&start, NULL, WORKERS));
    pthread_t threads[WORKERS];
    for (int i = 0; i < WORKERS; ++i) assert(!pthread_create(threads+i, NULL, share, NULL));
    for (int i = 0; i < WORKERS; ++i) assert(!pthread_join(threads[i], NULL));
    assert(!pthread_barrier_destroy(&start));
    uint64_t total;
    memcpy(&total, ram + 4096, sizeof total);
    assert(total == WORKERS * STEPS);
    assert(bloodx86_engine_account(engine, WORKERS * (STEPS+1), 0, WORKERS * STEPS) == 1);
}

static void test_host_fp_environment(void) {
    // The caller has non-default rounding and a sticky invalid flag.
    unsigned saved = _mm_getcsr();
    unsigned host = 0x7f81;
    assert(bloodx86_engine_invalidate(engine) == 1);
    uint32_t code[] = {0x1e221820, 0xd65f03c0}; // fdiv s0, s1, s2
    memcpy(ram, code, sizeof code);
    a64_core_GuestState cpu = {0};
    a64_core_CpuLocal local = {.fpsr = 1 << 27};
    cpu.v_lo[1] = 0x3f800000;
    _mm_setcsr(host);
    assert(bloodx86_engine_run_vcpu(engine, &cpu, &local, ram, sizeof ram, (uintptr_t)ram,
           permissions, 2, (uintptr_t)permissions, 1) == 1);
    assert(_mm_getcsr() == host && cpu.v_lo[0] == 0x7f800000);
    assert(local.fpsr == ((1 << 27) | 2));
    _mm_setcsr(saved);
}

int main(void) {
    assert(!blood_thread_enter());
    engine = bloodx86_engine_create(65536, 8, 0);
    assert(engine);
    test_publication();
    test_shared_snapshot();
    test_host_fp_environment();
    assert(!bloodx86_engine_destroy(engine));
    blood_thread_leave();
    puts("[C-ABI OK] generation, bytes and permissions checked, 4 concurrent readers, MXCSR restored");
}
