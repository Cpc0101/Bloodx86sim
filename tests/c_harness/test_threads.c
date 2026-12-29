#define _XOPEN_SOURCE 700
// Exercise cross-thread engine ownership, independent parallel code generation,
// and optional file-backed code with guest PCs outside the flat memory slice.
#include <assert.h>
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
typedef struct {
    uint64_t handle;
    uint32_t value;
} Guest;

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
        printf("[C-ABI OK] four concurrent guest engines, 4000 calls, %llu atomic increments\n",
               (unsigned long long)shared_ram[8]);
    }
    blood_thread_leave();
    return 0;
}
