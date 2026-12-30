// Check AArch64 reservations across native dispatches and interpreter edges.
#include "blood_arm64jit.h"
#include <assert.h>
#include <cpuid.h>
#include <stdio.h>
#include <string.h>

static _Alignas(4096) uint8_t memory[8193];
static uint8_t pages[] = {5, 3};
static uint64_t engine;
static const uint64_t tag = UINT64_C(0x9c00000000000000);
static const uint32_t skip = 0x14000001, ret = 0xd65f03c0;

static uint64_t run(a64_core_GuestState *st, a64_core_CpuLocal *local, unsigned n) {
    return bloodx86_engine_run_vcpu(engine, st, local, memory, 8192, (uintptr_t)memory,
        pages, 2, (uintptr_t)pages, n);
}

static void transfers(uint32_t load, uint32_t store, unsigned width, int pair) {
    // Separate blocks, so we can also stop between load and store.
    uint32_t words[] = {load, skip, store, ret};
    memcpy(memory, words, sizeof words);
    assert(bloodx86_engine_invalidate(engine) == 1);
    uint8_t *data = memory + 4096;
    unsigned part = pair ? width / 2 : width;
    uint64_t lo = 0, hi = 0;
    for (unsigned i = 0; i < 32; ++i) data[i] = (uint8_t)(0xfd - i*3);
    memcpy(&lo, data, part);
    if (pair) memcpy(&hi, data + part, part);
    uint8_t original[32];
    memcpy(original, data, sizeof original);
    for (unsigned test = 0; test < 8; ++test) {
        memcpy(data, original, sizeof original);
        a64_core_GuestState st = {.x = {[20] = tag + 4096}};
        a64_core_CpuLocal local = {.fpsr = 1};
        // Test 1 enters native code with an interpreted reservation.
        assert(run(&st, &local, test != 1) == 1);
        if (test == 1) st.pc = 8;
        assert(st.pc == 8 && !st.exit_reason && local.address == 4096 && local.width == width);
        assert(st.x[0] == lo && local.expected == lo && local.expected_hi == hi);
        if (pair) assert(st.x[1] == hi);
        st.x[0] = ~lo;
        st.x[1] = ~hi;
        st.x[20] = 4096; // Tags do not affect the reservation.
        if (test == 3) data[width - 1] ^= 1;
        if (test == 4) st.x[20] += 16;
        if (test == 5) local.width = width ^ 3;
        if (test == 6) local.width = 0;
        if (test == 7) pages[1] = 1;
        uint8_t expected[32];
        memcpy(expected, data, sizeof expected);
        if (test < 3)
            for (unsigned i = 0; i < width; ++i) expected[i] ^= 255;
        // Test 2 returns from native LDXR and single-steps STXR.
        assert(run(&st, &local, test != 2) == 1);
        if (test == 7) {
            assert(st.pc == 8 && st.exit_reason == 6 && st.exit_imm == 4096 && local.width == width);
            pages[1] = 3;
        } else {
            assert(local.width == 0 && st.x[3] == (test >= 3));
            assert(st.exit_reason == (test != 2));
            st.pc = 8;
            assert(run(&st, &local, 1) == 1 && st.x[3] == 1);
        }
        assert(!memcmp(expected, data, sizeof expected) && local.fpsr == 1);
    }
    // Both blocks are now in the dispatch table. A linked jump must
    // transfer the local monitor without going back through the scheduler.
    x64_jit_EngineStats before, after;
    assert(bloodx86_engine_stats(engine, &before) == 1);
    a64_core_GuestState st = {.x = {[20] = 4096, [3] = 7}};
    a64_core_CpuLocal local = {0};
    assert(run(&st, &local, 2) == 2 && st.exit_reason == 1 && !st.x[3] && !local.width);
    assert(bloodx86_engine_stats(engine, &after) == 1);
    assert(after.chained_blocks == before.chained_blocks + 1);
    assert(after.interp_blocks == before.interp_blocks);

    // A potentially concurrent reader cannot begin a new LL/SC sequence.
    x64_jit_NativeView view;
    x64_jit_NativeResult result;
    assert(bloodx86_engine_snapshot(engine, &view) == 1);
    st.pc = 0;
    assert(!bloodx86_run_snapshot(&view, &st, &local, (uintptr_t)memory, pages, 2,
                                  (uintptr_t)pages, 2, &result));
    assert(!st.pc && !st.exit_reason && !local.width && !result.blocks);
    if (width > 1) {
        st.x[20]++;
        assert(run(&st, &local, 1) == 1);
        assert(st.exit_reason == 6 && st.exit_imm == 4097 && !local.width);
    }
}

static void cancel(uint32_t middle) {
    uint32_t words[] = {0xc85ffe80, middle, 0xc803fe80, ret};
    assert(bloodx86_engine_invalidate(engine) == 1);
    memcpy(memory, words, sizeof words);
    memset(memory + 4096, 0, 16);
    a64_core_GuestState st = {.x = {[20] = 4096}};
    a64_core_CpuLocal local = {0};
    assert(run(&st, &local, 1) == 1);
    // All middle instructions leave the original value in RAM.
    assert(st.exit_reason == 1 && st.x[3] == 1 && !local.width);
}

static void unaligned_host(void) {
    // Aligned guest data in an unaligned embedding slice must never
    // reach CMPXCHG16B. A fault here would terminate the host process.
    uint32_t words[] = {0x4860fe82, ret}; // caspal x0,x1,x2,x3,[x20]
    assert(bloodx86_engine_invalidate(engine) == 1);
    uint8_t *ram = memory + 1;
    memcpy(ram, words, sizeof words);
    memset(ram + 4096, 0, 16);
    a64_core_GuestState st = {.x = {[2] = 13, [3] = 27, [20] = 4096}};
    a64_core_CpuLocal local = {0};
    assert(bloodx86_engine_run_vcpu(engine, &st, &local, ram, 8192, (uintptr_t)ram, pages, 2,
           (uintptr_t)pages, 1) == 1);
    assert(st.exit_reason == 1 && ram[4096] == 13 && ram[4104] == 27);
    x64_jit_EngineStats stats;
    assert(bloodx86_engine_stats(engine, &stats) == 1 && stats.interp_blocks == 1);
}

int main(void) {
    assert(!blood_thread_enter());
    engine = bloodx86_engine_create(65536, 8, 0);
    assert(engine);
    transfers(0x085ffe80, 0x0803fe80, 1, 0);
    transfers(0x485ffe80, 0x4803fe80, 2, 0);
    transfers(0x885ffe80, 0x8803fe80, 4, 0);
    transfers(0xc85ffe80, 0xc803fe80, 8, 0);
    transfers(0x887f0680, 0x88230680, 8, 1);
    unsigned a, b, c, d;
    if (__get_cpuid(1, &a, &b, &c, &d) && (c & bit_CMPXCHG16B))
        transfers(0xc87f8680, 0xc8238680, 16, 1);
    cancel(0xd5033f5f); // CLREX
    cancel(0xc89ffe81); // STLR
    cancel(0xc8e0fe81); // CASAL
    cancel(0xf8e00281); // LDADDAL
    unaligned_host();
    assert(!bloodx86_engine_destroy(engine));
    blood_thread_leave();
    puts("[C-ABI OK] exclusive monitors, linked blocks, mixed dispatch, contention guards");
    return 0;
}
