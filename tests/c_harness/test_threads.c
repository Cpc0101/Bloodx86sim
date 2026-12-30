#define _XOPEN_SOURCE 700
// Exercise cross-thread engine ownership, independent parallel code generation,
// and optional file-backed code with guest PCs outside the flat memory slice.
#include <assert.h>
#include <cpuid.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "blood_arm64jit.h"

enum { WORKERS = 4 };
static pthread_barrier_t ready;
enum { INCREMENTS = 50000 };
static _Alignas(64) uint64_t shared_ram[16];
static int cx16;
typedef struct {
    uint64_t handle;
    uint32_t value;
} Guest;

// The private decoder slice contains the program. ARM64's LDAXR/STLXR and
// LDAXP/STLXP loops operate on the same aligned data through fastmem.
static void exclusive_increments(int pair) {
    uint32_t single[32] = {
        0xc85ffe80, 0x91000400, 0xc803fe80, 0x35ffffa3, // retry on STXR failure
        0xf1000442, 0x54ffff61, 0xd65f03c0
    };
    uint32_t dual[32] = {
        0xc87f8680, 0x91000400, 0x91000c21, 0xc8238680, 0x35ffff83,
        0xf1000442, 0x54ffff41, 0xd65f03c0
    };
    uint64_t h = bloodx86_engine_create(65536, 8, 0);
    assert(h);
    a64_core_GuestState cpu = {.x = {[20] = pair ? 80 : 72, [2] = INCREMENTS}};
    int rc = pthread_barrier_wait(&ready);
    assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    uint64_t ran = bloodx86_engine_run(h, &cpu, (uint8_t *)(pair ? dual : single), sizeof single,
                                       (uintptr_t)shared_ram, INCREMENTS * 64);
    assert(ran >= 2 * INCREMENTS + 1 && cpu.exit_reason == 1 && !cpu.x[2] && !cpu.x[3]);
    x64_jit_EngineStats stats;
    assert(bloodx86_engine_stats(h, &stats) == 1 && !stats.interp_blocks);
    assert(!bloodx86_engine_destroy(h));
}

static void *run_guest(void *arg) {
    Guest *g = arg;
    assert(blood_thread_enter() == 0);
    uint32_t code[] = {0xd2800000u | (g->value << 5), 0xd65f03c0u};
    int rc = pthread_barrier_wait(&ready);
    assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    for (unsigned i = 0; i < 1000; ++i) {
        a64_core_GuestState cpu = {0};
        uint64_t n = bloodx86_engine_run(g->handle, &cpu, (uint8_t *)code, sizeof(code), 0, 2);
        assert(n == 1 && cpu.exit_reason == 1 && cpu.x[0] == g->value);
    }
    // Each translator receives a private decoder slice. The generated
    // LDADDAL instructions share only the separately supplied fastmem data.
    uint32_t kernel[32] = {
        0xf8e1029f, 0xf1000442, 0x54ffffc1, 0xd65f03c0
    };
    uint64_t atomic_engine = bloodx86_engine_create(65536, 8, 0);
    assert(atomic_engine);
    a64_core_GuestState cpu = {0};
    cpu.x[20] = 64;
    cpu.x[1] = 1;
    cpu.x[2] = INCREMENTS;
    rc = pthread_barrier_wait(&ready);
    assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
    assert(bloodx86_engine_run(atomic_engine, &cpu, (uint8_t *)kernel, sizeof kernel,
                               (uintptr_t)shared_ram, INCREMENTS + 2) == INCREMENTS + 1);
    assert(cpu.exit_reason == 1 && !cpu.x[2]);
    x64_jit_EngineStats stats;
    assert(bloodx86_engine_stats(atomic_engine, &stats) == 1 && !stats.interp_blocks);
    assert(!bloodx86_engine_destroy(atomic_engine));
    exclusive_increments(0);
    if (cx16) exclusive_increments(1);
    blood_thread_leave();
    return NULL;
}

int main(int argc, char **argv) {
    assert(blood_thread_enter() == 0);
    if (argc == 4) {
        uint64_t h = bloodx86_engine_create(65536, 8, 0);
        assert(h);
        assert(bloodx86_engine_load_aot(h, (const uint8_t *)argv[1], strlen(argv[1]), 0) > 0);
        for (int i = 0; i < 2; ++i) {
            a64_core_GuestState cpu = {0};
            cpu.pc = strtoull(argv[2], NULL, 0);
            uint8_t ram[4] = {0};
            assert(bloodx86_engine_run(h, &cpu, ram, sizeof(ram), 0, 4) > 0);
            assert(cpu.exit_reason == 1 && cpu.x[0] == strtoull(argv[3], NULL, 0));
            assert(bloodx86_engine_trim_idle(h) > 0);
        }
        assert(bloodx86_engine_destroy(h) == 0);
    } else {
        unsigned a, b, c, d;
        cx16 = __get_cpuid(1, &a, &b, &c, &d) && (c & bit_CMPXCHG16B);
        Guest guests[WORKERS];
        pthread_t workers[WORKERS];
        assert(pthread_barrier_init(&ready, NULL, WORKERS) == 0);
        for (unsigned i = 0; i < WORKERS; ++i) {
            guests[i] = (Guest){bloodx86_engine_create(65536, 8, 0), i + 1};
            assert(guests[i].handle);
            assert(pthread_create(&workers[i], NULL, run_guest, guests + i) == 0);
        }
        for (unsigned i = 0; i < WORKERS; ++i) {
            assert(pthread_join(workers[i], NULL) == 0);
            assert(bloodx86_engine_destroy(guests[i].handle) == 0);
        }
        assert(pthread_barrier_destroy(&ready) == 0);
        assert(shared_ram[8] == WORKERS * INCREMENTS);
        assert(shared_ram[9] == WORKERS * INCREMENTS);
        if (cx16) {
            assert(shared_ram[10] == WORKERS * INCREMENTS);
            assert(shared_ram[11] == WORKERS * INCREMENTS * 3);
        }
        printf("[C-ABI OK] four concurrent guest engines, 4000 calls, %llu atomic updates\n",
               (unsigned long long)(shared_ram[8] + shared_ram[9] + shared_ram[10]));
    }
    blood_thread_leave();
    return 0;
}
