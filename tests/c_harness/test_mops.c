// Compare whole translated MOPS loops to memmove/memset. Inspect partial
// writes at permission faults, including retries at the same guest PC.
#include "blood_arm64jit.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096, PAGES = 12, SIZE = PAGE * PAGES };
static _Alignas(PAGE) unsigned char image[SIZE], expected[SIZE];
static uint8_t pages[PAGES];
static uint64_t engine;
static const uint64_t dst_tag = UINT64_C(0xbc00000000000000);
static const uint64_t src_tag = UINT64_C(0x2a00000000000000);
static const uint32_t ret = 0xd65f03c0;
enum operation { FORWARD, MOVE, FILL };

static void program(enum operation op, unsigned dst, unsigned src, unsigned count) {
    uint32_t base = (op == MOVE ? 0x1d000400u : op == FILL ? 0x19c00400u : 0x19000400u)
        | (src << 16) | (count << 5) | dst;
    uint32_t phase = op == FILL ? 0x4000 : 0x400000;
    uint32_t words[] = {base, base | phase, base | (phase * 2), ret};
    memcpy(image, words, sizeof words);
    assert(bloodx86_engine_invalidate(engine) == 1);
}

static void prepare(void) {
    pages[0] = 5;
    for (unsigned i = 1; i < PAGES; ++i) pages[i] = 3;
    for (unsigned i = PAGE; i < SIZE; ++i) image[i] = (uint8_t)((i * 33u) ^ (i >> 5));
    memcpy(expected, image, SIZE);
}

static void run(a64_core_GuestState *cpu, a64_core_CpuLocal *local) {
    x64_jit_EngineStats a, b;
    assert(bloodx86_engine_stats(engine, &a) == 1);
    assert(bloodx86_engine_run_vcpu(engine, cpu, local, image, SIZE, (uintptr_t)image,
                                   pages, PAGES, (uintptr_t)pages, 1) == 1);
    assert(bloodx86_engine_stats(engine, &b) == 1);
    assert(a.interp_blocks == b.interp_blocks);
    assert(!memcmp(image, expected, SIZE));
}

static void whole_loops(void) {
    static const unsigned sizes[] = {0, 1, 7, 15, 16, 17, 31, 32, 63, 64, 127,
        4095, 4096, 4097, 8190, 8192, 8193, 15123};
    static const int deltas[] = {-4096, -17, -1, 0, 1, 2, 15, 16, 17, 4095, 4096};
    for (int op = FORWARD; op <= FILL; ++op) {
        program(op, 22, 26, 19);
        for (unsigned j = 0; j < sizeof sizes / sizeof *sizes; ++j) {
            for (unsigned k = 0; k < sizeof deltas / sizeof *deltas; ++k) {
                unsigned n = sizes[j], s = 3 * PAGE + (k * 71 + j * 97) % PAGE;
                unsigned d = op == MOVE ? s + deltas[k] : 8 * PAGE + k * 73;
                prepare();
                a64_core_GuestState cpu = {.nzcv = 0xf0000000};
                a64_core_CpuLocal local = {.width = 4};
                cpu.x[22] = dst_tag + d;
                cpu.x[26] = src_tag + s;
                cpu.x[19] = n;
                if (op == FILL) memset(expected + d, (int)(s & 255), n);
                else memmove(expected + d, expected + s, n);
                run(&cpu, &local);
                int backward = op == MOVE && d > s && d - s < n;
                assert(cpu.exit_reason == 1 && cpu.insn_count == 4 && !cpu.nzcv && !cpu.x[19]);
                assert(cpu.x[22] == dst_tag + d + (backward ? 0 : n));
                assert(cpu.x[26] == src_tag + s + (backward || op == FILL ? 0 : n));
                assert(local.width == (n ? 0 : 4));
            }
        }
    }
}

static void replay_faults(void) {
    program(FORWARD, 0, 1, 2);
    prepare();
    const unsigned n = 3 * PAGE + 37;
    const unsigned src = PAGE, dst = 5 * PAGE;
    a64_core_GuestState cpu = {.x = {dst_tag + dst, src_tag + src, n}, .nzcv = 0xb0000000};
    a64_core_CpuLocal local = {.width = 8};
    pages[1] = pages[2] = 2;
    pages[5] = pages[7] = pages[8] = 1;
    // Neither operand may advance until the first chunk commits.
    for (int attempt = 0; attempt < 2; ++attempt) {
        run(&cpu, &local);
        assert(cpu.exit_reason == 6 && cpu.exit_imm == (attempt ? dst : src));
        assert(!cpu.pc && !cpu.insn_count && cpu.nzcv == 0xb0000000 && local.width == 8);
        assert(cpu.x[2] == n && cpu.x[0] == dst_tag + dst && cpu.x[1] == src_tag + src);
        pages[attempt ? 5 : 1] = 3;
    }
    // Fault on a source page, then a later destination page, then the
    // epilogue. Mutate consumed bytes to catch accidental re-execution.
    for (unsigned p = 1; p <= 3; ++p) {
        memcpy(expected + dst + (p - 1) * PAGE, image + src + (p - 1) * PAGE, PAGE);
        run(&cpu, &local);
        assert(cpu.exit_reason == 6 && cpu.exit_imm == (p == 1 ? src : dst) + p * PAGE);
        assert(cpu.pc == (p == 3 ? 8 : 4) && cpu.insn_count == cpu.pc / 4);
        assert(!local.width && !cpu.nzcv && cpu.x[2] == (uint64_t)p * PAGE - n);
        assert(cpu.x[0] == dst_tag + dst + n && cpu.x[1] == src_tag + src + n);
        image[src + (p - 1) * PAGE] ^= 0xff;
        expected[src + (p - 1) * PAGE] ^= 0xff;
        pages[cpu.exit_imm / PAGE] = 3;
    }
    memcpy(expected + dst + 3 * PAGE, image + src + 3 * PAGE, 37);
    run(&cpu, &local);
    assert(cpu.exit_reason == 1 && cpu.insn_count == 4 && !cpu.x[2]);
}

static void invalid_residue(void) {
    program(FILL, 0, 31, 2);
    prepare();
    for (unsigned k = 0; k < 2; ++k) {
        a64_core_CpuLocal local = {.width = 8};
        a64_core_GuestState cpu = {.pc = k ? 8 : 4, .nzcv = k ? 0 : 0x20000000};
        cpu.x[0] = 2 * PAGE;
        cpu.x[2] = -(uint64_t)PAGE;
        run(&cpu, &local);
        assert(cpu.exit_reason == 5 && cpu.pc == (k ? 8 : 4) && cpu.insn_count == 1);
        assert(cpu.exit_imm == (k ? 0x19df8440 : 0x19df4440) && local.width == 8);
    }
}

static void zero_line(void) {
    uint32_t words[] = {0xd50b7421, ret};
    memcpy(image, words, sizeof words);
    assert(bloodx86_engine_invalidate(engine) == 1);
    prepare();
    a64_core_CpuLocal local = {0};
    a64_core_GuestState cpu = {.x = {[1] = dst_tag + SIZE - 1}};
    pages[PAGES - 1] = 1;
    run(&cpu, &local);
    assert(cpu.exit_reason == 6 && cpu.exit_imm == SIZE - 64 && !cpu.pc && !cpu.insn_count);
    pages[PAGES - 1] = 2;
    memset(expected + SIZE - 64, 0, 64);
    run(&cpu, &local);
    assert(cpu.exit_reason == 1 && cpu.insn_count == 2);
}

int main(void) {
    assert(!blood_thread_enter());
    engine = bloodx86_engine_create(65536, 8, 0);
    assert(engine);
    whole_loops();
    replay_faults();
    invalid_residue();
    zero_line();
    assert(!bloodx86_engine_destroy(engine));
    blood_thread_leave();
    puts("[C-ABI OK] 594 native copy/fill sequences, fault retries, DC ZVA");
}
