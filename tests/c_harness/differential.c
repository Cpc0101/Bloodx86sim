// Test-only reference engine. Unicorn is neither linked into nor loaded by
// Bloodx86sim. Each case starts from identical registers and guest data.
#define _POSIX_C_SOURCE 200809L
#include "blood_arm64jit.h"
#include <unicorn/unicorn.h>
#include <unicorn/arm64.h>
#include <stdint.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do { uc_err err = (call); if (err) { \
    fprintf(stderr, "%s: %s\n", #call, uc_strerror(err)); exit(2); } } while (0)

enum { DATA = 0x200000, BYTES = 2048, PC = 0x10000, SIZE = DATA + 4096 };
static _Alignas(16) unsigned char mem[SIZE];
static unsigned char backup[BYTES], oracle[BYTES];
static uint8_t pages[SIZE / 4096];
static uint64_t seed = UINT64_C(0x96dd720f9bcb419b);

static uint64_t next_value(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static int xreg(int i) {
    if (i < 29) return UC_ARM64_REG_X0 + i;
    return i == 29 ? UC_ARM64_REG_X29 : UC_ARM64_REG_X30;
}

static void transfer(uc_engine *uc, a64_core_GuestState *st, int writing) {
    for (int i = 0; i < 31; ++i) {
        if (writing) CHECK(uc_reg_write(uc, xreg(i), &st->x[i]));
        else CHECK(uc_reg_read(uc, xreg(i), &st->x[i]));
    }
    for (int i = 0; i < 32; ++i) {
        uint64_t vec[] = {st->v_lo[i], st->v_hi[i]};
        if (writing) CHECK(uc_reg_write(uc, UC_ARM64_REG_Q0 + i, vec));
        else {
            CHECK(uc_reg_read(uc, UC_ARM64_REG_Q0 + i, vec));
            st->v_lo[i] = vec[0];
            st->v_hi[i] = vec[1];
        }
    }
    if (writing) {
        CHECK(uc_reg_write(uc, UC_ARM64_REG_SP, &st->sp));
        CHECK(uc_reg_write(uc, UC_ARM64_REG_NZCV, &st->nzcv));
    } else {
        CHECK(uc_reg_read(uc, UC_ARM64_REG_SP, &st->sp));
        CHECK(uc_reg_read(uc, UC_ARM64_REG_PC, &st->pc));
        CHECK(uc_reg_read(uc, UC_ARM64_REG_NZCV, &st->nzcv));
    }
}

static int control_flow(uint32_t word) {
    return (word & 0x7c000000u) == 0x14000000u || (word & 0xff000000u) == 0x54000000u ||
           (word & 0x7c000000u) == 0x34000000u || (word & 0xfe000000u) == 0xd6000000u;
}

static void init(a64_core_GuestState *st, uint64_t pc, uint32_t opcode, unsigned attempt) {
    static const uint64_t bits[] = {
        0, 1, UINT64_MAX, INT64_MAX, UINT64_C(1)<<63, 0x80000000, 0xffffffff, 0x7fffffff
    };
    st->pc = pc;
    st->sp = DATA + 1024;
    st->nzcv = (next_value() & 15) << 28;
    for (unsigned i = 0; i < 31; ++i) st->x[i] = next_value();
    if (attempt < 8) {
        st->x[1] = bits[attempt];
        st->x[2] = bits[(attempt + 1) % 8];
    }
    st->x[20] = DATA + 1024;
    st->x[21] = 2;
    for (unsigned i = 0; i < 32; ++i) {
        st->v_lo[i] = next_value();
        st->v_hi[i] = next_value();
    }
    static const uint64_t lanes[][2] = {
        {0, 0x8000000080008000}, {UINT64_MAX, 0x8000000000000000},
        {0x7ff0000000000000, 0x7f800000ff800000}, {0xfff0000000000000, 0x7c00fc007e557c12},
        {0x7ff12345ff801234, 0x80018080007f7f80}, {0xfff800007fcaface, 0x8000000100000001},
        {0x7fefffffffffffff, 0x7f7fffff7bfffbff}, {1, 0x8000000080008000}
    };
    if (attempt < 8) {
        for (unsigned lane = 0; lane < 4; ++lane) {
            unsigned choice = (attempt + 2 * lane + 6) % 8;
            st->v_lo[lane] = lanes[choice][0];
            st->v_hi[lane] = lanes[choice][1];
        }
    }
    // --samples=32 adds directed cancellation, rounding ties, subnormal
    // boundaries and integer division overflow to the ordinary random run.
    static const uint64_t cases[][3] = {
        {0x3ff0000000000000, 0x3ca0000000000000, 0xbff0000000000000},
        {0xbff0000000000000, 0xbca0000000000000, 0x3ff0000000000000},
        {0x0010000000000000, 0x3fefffffffffffff, 0x8000000000000001},
        {0x000fffffffffffff, 0x3ff0000000000001, 0x0010000000000000},
        {0x7fefffffffffffff, 0x3ff0000000000001, 0xffefffffffffffff},
        {0x3ff0000000000001, 0x3feffffffffffffe, 0xbff0000000000000},
        {0x8000000000000000, 0x8000000000000000, 0x8000000000000000},
        {0, 0x7ff0000000000000, 0xfff8000012345678},
        {0x7ff8000000000001, 0xfff0000000001234, 0x7ff8000000abcdef},
        {0x7ff0000000000000, 0xfff0000000000000, 1},
        {0x8000000000000001, 0, 0x8000000000000000},
        {0x41dfffffffe00000, 0x41e0000000000000, 0xc1e0000000000000},
        {0xc1e0000000100000, 0x43e0000000000000, 0x43f0000000000000},
        {0x0080000000800000, 0x3f7fffff3f800001, 0x8000000100000000},
        {0x7bff04007c000001, 0x3c003bff0000fc00, 0x0000800100000000},
        {0x8000800080008000, 0x8000800080008000, 0x7fff7fff80008000},
    };
    if (attempt >= 16 && attempt < 32) {
        unsigned j = attempt - 16;
        st->v_lo[1] = cases[j][0];
        st->v_lo[2] = cases[j][1];
        st->v_lo[0] = st->v_lo[3] = cases[j][2];
        st->v_hi[1] = cases[(j + 8) % 16][0];
        st->v_hi[2] = cases[(j + 8) % 16][1];
        st->v_hi[0] = st->v_hi[3] = cases[(j + 8) % 16][2];
        st->x[1] = bits[(j + 4) % 8];
        st->x[2] = j < 8 ? UINT64_MAX : 0;
    }
    if (control_flow(opcode)) {
        st->nzcv = (uint64_t)(attempt & 15) << 28;
        if ((opcode & 0xfe000000u) == 0xd6000000u) {
            unsigned reg = (opcode >> 5) & 31;
            if (reg != 31) st->x[reg] = attempt & 1 ? pc - 4 : pc + 8;
        } else if (attempt == 8) st->x[1] = UINT64_C(1) << 32;
    }
    // MOPS option A. P consumes a positive byte count. M/E receive
    // end pointers with a negative residue, or the original bases with a
    // positive residue for a backward move. Keep all data inside the window.
    if ((opcode & 0xfb200c00u) == 0x19000400u) {
        static const unsigned sizes[] = {0, 1, 7, 16, 31, 64, 127, 193, 256, 333, 511};
        int fill = ((opcode >> 22) & 3) == 3;
        int generic = (opcode >> 26) & 1;
        unsigned phase = (opcode >> (fill ? 14 : 22)) & 3;
        uint64_t n = attempt < sizeof sizes / sizeof *sizes ? sizes[attempt] : next_value() % 512;
        uint64_t src = DATA + 768;
        uint64_t dst = !generic ? DATA + 128 : src + (attempt % 3) * 8 - 8;
        int backward = generic && dst > src && dst - src < n;
        int forward_residue = phase && !backward;
        st->x[0] = dst + (forward_residue ? n : 0);
        if (!fill) st->x[1] = src + (forward_residue ? n : 0);
        st->x[2] = forward_residue ? 0 - n : n;
        if (phase) st->nzcv = 0;
    }
    // Keep writes within the implemented FPCR and FPSR fields.
    st->x[24] &= 0x07c80000;
    st->x[25] &= 0xf800009f;
    for (size_t i = 0; i < BYTES; ++i) backup[i] = next_value();
    // Random data alone almost never exercises a successful CAS or CASP.
    if (!(attempt & 1) && ((opcode & 0x3fa07c00) == 0x08a07c00 ||
                           (opcode & 0xbfa07c00) == 0x08207c00)) {
        unsigned pair = !(opcode & 0x00800000);
        unsigned size = 1u << ((opcode >> 30) + (pair ? 2 : 0));
        unsigned first = (opcode >> 16) & 31;
        for (unsigned j = 0; j <= pair; ++j) {
            uint64_t x = first + j == 31 ? 0 : st->x[first + j];
            memcpy(backup + 1024 + j * size, &x, size);
        }
    }
}

static int compare(const a64_core_GuestState *exp, const a64_core_GuestState *got,
                   unsigned extra, char *why) {
    if (got->exit_reason) return sprintf(why, "exit=%" PRIu64, got->exit_reason);
    if (got->pc != exp->pc + extra) return sprintf(why, "pc=%" PRIx64 " expected=%" PRIx64,
                                                  got->pc, exp->pc + extra);
#define REG(reg) do { if (exp->reg != got->reg) return sprintf(why, #reg "=%016" PRIx64 \
    " expected=%016" PRIx64, got->reg, exp->reg); } while (0)
    REG(sp);
    REG(nzcv);
    for (int i = 0; i < 31; ++i) REG(x[i]);
    for (int i = 0; i < 32; ++i) { REG(v_lo[i]); REG(v_hi[i]); }
    for (unsigned i = 0; i < BYTES; ++i)
        if (oracle[i] != mem[DATA+i]) return sprintf(why, "memory[%x]=%02x expected=%02x",
                                                      DATA+i, mem[DATA+i], oracle[i]);
    return 0;
}

// The independent QEMU driver exchanges a single small, atomic pipe write
// per test case. See tests/guest/oracle.S for the guest side of this ABI.
struct wire {
    uint8_t data[BYTES];
    uint64_t x[31], sp, nzcv, pc;
    uint64_t q[32][2];
    uint32_t fpcr, fpsr;
};
_Static_assert(sizeof(struct wire) == 2840, "guest oracle layout");

static void reference(FILE *send, FILE *recv, const a64_core_GuestState *start,
                      a64_core_GuestState *expected, a64_core_CpuLocal *state) {
    struct wire w;
    memcpy(w.data, backup, BYTES);
    memcpy(w.x, start->x, sizeof w.x);
    w.sp = start->sp;
    w.nzcv = start->nzcv;
    w.pc = start->pc;
    w.fpcr = state->fpcr;
    w.fpsr = state->fpsr;
    for (int i = 0; i < 32; ++i) {
        w.q[i][0] = start->v_lo[i];
        w.q[i][1] = start->v_hi[i];
    }
    if (fwrite(&w, sizeof w, 1, send) != 1 || fflush(send) ||
        fread(&w, sizeof w, 1, recv) != 1) {
        fprintf(stderr, "reference process failed at 0x%" PRIx64 "\n", w.pc);
        exit(2);
    }
    memcpy(oracle, w.data, BYTES);
    memcpy(expected->x, w.x, sizeof w.x);
    expected->sp = w.sp;
    expected->nzcv = w.nzcv;
    // The oracle writes 0 or the address of its register record for
    // taken branches. A fall-through leaves the input PC unchanged.
    if (w.pc == 0) expected->pc = start->pc - 4;
    else if (w.pc == DATA + BYTES) expected->pc = start->pc + 8;
    else if (w.pc == start->pc) expected->pc = start->pc + 4;
    else exit(2);
    state->fpcr = w.fpcr;
    state->fpsr = w.fpsr;
    for (int i = 0; i < 32; ++i) {
        expected->v_lo[i] = w.q[i][0];
        expected->v_hi[i] = w.q[i][1];
    }
}

static uint64_t option(const char *name, uint64_t fallback) {
    const char *s = getenv(name);
    return s ? strtoull(s, NULL, 0) : fallback;
}

// A separate inventory mode for tests/isa_survey.py. The result means
// "the interpreter did not report EXIT_UNIMPL", not semantic equivalence.
static int probe(void) {
    if (blood_thread_enter()) return 2;
    uint64_t h = bloodx86_engine_create(1 << 20, 16, 0);
    if (!h) return 2;
    pages[PC / 4096] = 5;
    pages[DATA / 4096] = 3;
    uint32_t word;
    while (scanf("%x", &word) == 1) {
        a64_core_GuestState st = {.pc = PC, .sp = DATA + 1024};
        a64_core_CpuLocal local = {0};
        for (int i = 0; i < 31; ++i) st.x[i] = st.sp;
        // A MOPS continuation with zero residue is always in range.
        if ((word & 0xfb200c00u) == 0x19000400u && ((word >> 5) & 31) < 31)
            st.x[(word >> 5) & 31] = 0;
        memset(mem + DATA, 0, 4096);
        memcpy(mem + PC, &word, sizeof word);
        bloodx86_engine_run_vcpu(h, &st, &local, mem, SIZE, (uintptr_t)mem,
                                 pages, sizeof pages, (uintptr_t)pages, 0);
        if (st.exit_reason == 5) printf("%08x\n", word);
    }
    bloodx86_engine_destroy(h);
    blood_thread_leave();
    return ferror(stdin) || !feof(stdin);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--probe")) return probe();
    const unsigned samples = option("BX_ISA_SAMPLES", 16);
    const unsigned flags = option("BX_ISA_FLAGS", 0);
    const a64_core_CpuLocal initial = {
        .fpcr = option("BX_ISA_FPCR", 0), .fpsr = option("BX_ISA_FPSR", 0)
    };
    const int internal = option("BX_ISA_INTERP", 0) != 0;
    const int context = internal || flags || initial.fpcr || initial.fpsr;
    seed = option("BX_ISA_SEED", seed);
    memset(pages, 5, sizeof pages);
    pages[DATA / 4096] = 3;
    FILE *send = NULL, *recv = NULL;
    if (argc == 3) {
        send = fdopen(atoi(argv[1]), "wb");
        recv = fdopen(atoi(argv[2]), "rb");
        if (!send || !recv) return 2;
    }
    uc_engine *uc = NULL;
    if (!send && !internal) {
        CHECK(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
        CHECK(uc_ctl_set_cpu_model(uc, UC_CPU_ARM64_MAX));
        CHECK(uc_mem_map(uc, 0, SIZE, UC_PROT_ALL));
    }
    if (blood_thread_enter()) return 2;
    uint64_t h = bloodx86_engine_create(32 << 20, 16, 0);
    if (!h) return 2;
    if (!getenv("BLOODX86SIM_NO_FMA") && __builtin_cpu_supports("avx") &&
        __builtin_cpu_supports("fma")) bloodx86_engine_enable_fma(h, 1);
    const int strict = option("BX_ISA_REQUIRE_JIT", 0) != 0;
    x64_jit_EngineStats previous = {0};
    unsigned count = 0, executions = 0, failures = 0;
    uint32_t opcode;
    char assembly[256];
    while (scanf("%x %255[^\n]", &opcode, assembly) == 2) {
        unsigned pc = PC + count++ * 16 + 4;
        if (pc + 8 > DATA) return 2;
        uint32_t seq[] = {opcode, 0x14000001}; // B +4 ends the native block
        memcpy(mem + pc, seq, sizeof seq);
        if (uc) CHECK(uc_mem_write(uc, pc, seq, sizeof seq));
        unsigned printed = 0;
        for (unsigned i = 0; i < samples; ++i) {
            a64_core_GuestState start = {0}, expected = {0};
            init(&start, pc, opcode, i);
            a64_core_CpuLocal state = initial;
            if (internal) {
                expected = start;
                memcpy(mem + DATA, backup, BYTES);
                if (bloodx86_engine_run_vcpu(h, &expected, &state, mem, SIZE, (uintptr_t)mem,
                                             pages, sizeof pages, (uintptr_t)pages, 0) != 1 ||
                    expected.exit_reason) {
                    fprintf(stderr, "%08x  %s  interpreter failed\n", opcode, assembly);
                    ++failures;
                    break;
                }
                memcpy(oracle, mem + DATA, BYTES);
            } else if (send) reference(send, recv, &start, &expected, &state);
            else {
                CHECK(uc_mem_write(uc, DATA, backup, BYTES));
                transfer(uc, &start, 1);
                CHECK(uc_reg_write(uc, UC_ARM64_REG_FPCR, &state.fpcr));
                CHECK(uc_reg_write(uc, UC_ARM64_REG_FPSR, &state.fpsr));
                uc_err err = uc_emu_start(uc, pc, pc + 4, 0, 1);
                if (err) {
                    fprintf(stderr, "%08x  %s  oracle: %s\n", opcode, assembly, uc_strerror(err));
                    ++failures;
                    break;
                }
                transfer(uc, &expected, 0);
                CHECK(uc_reg_read(uc, UC_ARM64_REG_FPCR, &state.fpcr));
                CHECK(uc_reg_read(uc, UC_ARM64_REG_FPSR, &state.fpsr));
                CHECK(uc_mem_read(uc, DATA, oracle, BYTES));
            }
            for (int native = internal; native <= 1; ++native) {
                a64_core_GuestState got = start;
                memcpy(mem + DATA, backup, BYTES);
                a64_core_CpuLocal local = initial;
                int fp_system = (opcode & 0xffdfffc0u) == 0xd51b4400u;
                uint64_t ran = (context || fp_system) ?
                    bloodx86_engine_run_vcpu(h, &got, &local, mem, SIZE, (uintptr_t)mem,
                                             pages, sizeof pages, (uintptr_t)pages, native) :
                    native ?
                    bloodx86_engine_run(h, &got, mem, SIZE, (uintptr_t)mem, 1) :
                    bloodx86_cpu_step(&got, mem, SIZE);
                char why[180] = "no progress";
                ++executions;
                int mismatch = ran != 1 || compare(&expected, &got, native && !control_flow(opcode) ? 4 : 0, why);
                if (!mismatch && internal &&
                    (state.width != local.width || state.address != local.address ||
                     state.expected != local.expected || state.expected_hi != local.expected_hi)) {
                    mismatch = sprintf(why, "exclusive monitor differs");
                }
                if (!mismatch && flags > (unsigned)native &&
                    (state.fpcr != local.fpcr || state.fpsr != local.fpsr)) {
                    snprintf(why, sizeof why, "fpcr=%08x fpsr=%08x expected=%08x/%08x",
                             local.fpcr, local.fpsr, state.fpcr, state.fpsr);
                    mismatch = 1;
                }
                if (mismatch) {
                    if (!(printed & (1u << native)))
                        fprintf(stderr, "%08x  %-34s %s #%u %s\n", opcode, assembly,
                                native ? "engine" : "interp", i, why);
                    printed |= 1u << native;
                    ++failures;
                }
            }
        }
        if (strict) {
            x64_jit_EngineStats after;
            if (bloodx86_engine_stats(h, &after) != 1) return 2;
            if (after.jit_compiles == previous.jit_compiles || after.interp_blocks != previous.interp_blocks) {
                fprintf(stderr, "%08x  %-34s did not run entirely in native code\n", opcode, assembly);
                ++failures;
            }
            previous = after;
        }
    }
    x64_jit_EngineStats stats;
    if (bloodx86_engine_stats(h, &stats) != 1) return 2;
    printf("%u instructions, %u comparisons, %u failures, %" PRIu64 " JIT blocks\n",
           count, executions, failures, stats.jit_compiles);
    bloodx86_engine_destroy(h);
    blood_thread_leave();
    if (uc) CHECK(uc_close(uc));
    return failures || !count;
}
