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

static void test_idle(void) {
    // Finish a ticket from before trim while the exact same PC and bytes
    // are waiting on a post-trim ticket. The older generation cannot win.
    assert(bloodx86_engine_trim_idle(engine));
    uint64_t old = offer(15);
    assert(bloodx86_engine_trim_idle(engine));
    uint64_t fresh = offer(15);
    assert(bloodx86_compile_ticket(old) == 1 && !publish(old));
    assert(bloodx86_compile_ticket(fresh) == 1 && publish(fresh) == 1);
    assert(bloodx86_engine_trim_idle(engine));
    uint64_t used = 0;
    for (unsigned pass = 0; pass < 5; ++pass) {
        for (unsigned i = 0; i < 48; ++i) {
            uint32_t words[] = {0xd2800000 | ((i+1) << 5), 0xd65f03c0};
            memcpy(ram + 8*i, words, sizeof words);
            a64_core_GuestState cpu = {.pc = 8*i};
            assert(bloodx86_engine_run_mapped(engine, &cpu, ram, sizeof ram, (uintptr_t)ram,
                   permissions, 2, (uintptr_t)permissions, 1) == 1);
            assert(cpu.x[0] == i+1 && cpu.exit_reason == 1);
        }
        x64_jit_EngineStats stats;
        x64_jit_EngineMemory memory;
        assert(bloodx86_engine_stats(engine, &stats) == 1);
        if (!pass) used = stats.code_bytes_used;
        assert(used > 4096 && stats.code_bytes_used == used);
        int measured = bloodx86_engine_memory(engine, &memory);
        assert(measured == 0 || measured == 1);
        if (measured) {
            assert(memory.dispatch_resident == 4096 && memory.slab_resident >= used);
            assert(memory.slab_capacity == 65536 && memory.dispatch_capacity == 4096);
        }
        assert(bloodx86_engine_trim_idle(engine) == 4096 + stats.slab_committed_bytes);
        assert(bloodx86_engine_stats(engine, &stats) == 1);
        assert(!stats.code_bytes_used && !stats.slab_committed_bytes);
        if (measured) {
            assert(bloodx86_engine_memory(engine, &memory) == 1);
            assert(!memory.dispatch_resident && !memory.slab_resident);
        }
    }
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

static void test_structure_faults(void) {
    // ST4 and LD4, v31..v2, [x1], #64. The transfer crosses a page
    // boundary. A top-byte tag survives post-indexing on success.
    static _Alignas(4096) uint8_t image[3 * 4096];
    uint8_t pages[] = {5, 3, 0};
    const uint64_t tag = UINT64_C(0xab00000000000000);
    const unsigned base = 8192 - 31;
    for (unsigned load = 0; load < 2; ++load) {
        uint32_t code[] = {load ? 0x4cdf003f : 0x4c9f003f, 0xd65f03c0};
        memcpy(image, code, sizeof code);
        assert(bloodx86_engine_invalidate(engine) == 1);
        pages[2] = load ? 2 : 1;
        memset(image + base - 1, 0xa5, 66);
        a64_core_GuestState before = {0};
        before.x[1] = tag + base;
        uint8_t expected[64];
        for (unsigned i = 0; i < 64; ++i) {
            unsigned v = (31 + i % 4) % 32, k = i / 4;
            expected[i] = (uint8_t)(i + 1);
            ((uint8_t *)(k < 8 ? before.v_lo + v : before.v_hi + v))[k % 8] = expected[i];
        }
        if (load) memcpy(image + base, expected, 64);
        a64_core_GuestState cpu = before;
        if (load) {
            memset(cpu.v_lo, 0, sizeof cpu.v_lo);
            memset(cpu.v_hi, 0, sizeof cpu.v_hi);
        }
        a64_core_GuestState initial = cpu;
        uint8_t original[66];
        memcpy(original, image + base - 1, sizeof original);
        x64_jit_EngineStats old, after;
        assert(bloodx86_engine_stats(engine, &old) == 1);
        assert(bloodx86_engine_run_mapped(engine, &cpu, image, sizeof image, (uintptr_t)image,
               pages, 3, (uintptr_t)pages, 1) == 1);
        assert(cpu.exit_reason == 6 && cpu.exit_imm == base && !cpu.pc && !cpu.insn_count);
        assert(cpu.x[1] == initial.x[1] && !memcmp(original, image + base - 1, sizeof original));
        assert(!memcmp(cpu.v_lo, initial.v_lo, sizeof cpu.v_lo));
        assert(!memcmp(cpu.v_hi, initial.v_hi, sizeof cpu.v_hi));
        pages[2] = 3;
        cpu = initial;
        assert(bloodx86_engine_run_mapped(engine, &cpu, image, sizeof image, (uintptr_t)image,
               pages, 3, (uintptr_t)pages, 1) == 1);
        assert(cpu.exit_reason == 1 && cpu.x[1] == tag + base + 64 && cpu.insn_count == 2);
        assert(!memcmp(image + base, expected, 64) && image[base - 1] == 0xa5 && image[base + 64] == 0xa5);
        assert(!memcmp(cpu.v_lo, before.v_lo, sizeof cpu.v_lo));
        assert(!memcmp(cpu.v_hi, before.v_hi, sizeof cpu.v_hi));
        assert(bloodx86_engine_stats(engine, &after) == 1);
        assert(after.jit_compiles == old.jit_compiles + 1 && after.interp_blocks == old.interp_blocks);
    }
}

static void test_saturation_flags(void) {
    // A saturating instruction inside a fused loop must update the saved
    // chain context even while RSI is being used as the loop counter.
    uint32_t code[] = {0x6e210c00, 0xf1000400, 0x54ffffc1, 0x1e241862, 0xd65f03c0};
    memcpy(ram, code, sizeof code);
    assert(bloodx86_engine_invalidate(engine) == 1);
    unsigned saved = _mm_getcsr();
    for (unsigned i = 0; i < 2; ++i) {
        a64_core_GuestState cpu = {0};
        unsigned count = i ? 4100 : 17;
        cpu.x[0] = count;
        cpu.v_lo[1] = 1;
        cpu.v_lo[3] = 0x3f800000;
        a64_core_CpuLocal local = {.fpsr = 0x10};
        _mm_setcsr(0x7f81);
        assert(bloodx86_engine_run_vcpu(engine, &cpu, &local, ram, sizeof ram, (uintptr_t)ram,
               permissions, 2, (uintptr_t)permissions, 8) != 0);
        assert(cpu.exit_reason == 1 && cpu.insn_count == count * 3 + 2 && cpu.x[0] == 0);
        assert(cpu.v_lo[0] == (i ? 255 : count) && cpu.v_lo[2] == 0x7f800000);
        assert(_mm_getcsr() == 0x7f81 && local.fpsr == (0x12u | (i << 27)));
    }
    _mm_setcsr(saved);
}

static void test_fp_control_chain(void) {
    // Observe and clear an exception before the end of the same FP block.
    // UQADD contributes QC while RSI holds the memory base. Two FPCR
    // writes then change the result of an exact halfway addition.
    uint32_t code[] = {
        0xd53b4420, 0xd51b443f, 0x1e221820, 0xd53b4421, // mrs, clear, fdiv, mrs
        0xd51b4424, 0xd53b4422, 0x6e230c00, 0xd53b4423, // msr, mrs, uqadd, mrs
        0xf9000283, 0xd51b4405, 0xd53b4406,             // str, set mode, read back
        0x1e252882, 0xd53b4427, 0xd51b441f,             // fadd, mrs, default mode
        0x1e252886, 0xd53b4408, 0xd53b4429, 0xd65f03c0  // fadd, mrs, mrs, ret
    };
    memcpy(ram, code, sizeof code);
    assert(bloodx86_engine_invalidate(engine) == 1);
    x64_jit_EngineStats before, after;
    assert(bloodx86_engine_stats(engine, &before) == 1);
    unsigned saved = _mm_getcsr();
    for (unsigned pass = 0; pass < 8; ++pass) {
        a64_core_GuestState cpu = {0};
        a64_core_CpuLocal local = {.fpsr = (1u << 27) | 1};
        unsigned rounding = pass & 3u;
        cpu.x[4] = UINT64_C(0xffffffff80000080);
        cpu.x[5] = (rounding << 22) | 0xf80000ffu;
        cpu.x[20] = 4096;
        cpu.v_lo[1] = cpu.v_lo[4] = 0x3f800000;
        cpu.v_lo[5] = 0x33800000;
        cpu.v_lo[3] = 0xff000000;
        _mm_setcsr(0x7f81);
        if (pass < 4) {
            assert(bloodx86_engine_run_vcpu(engine, &cpu, &local, ram, sizeof ram,
                   (uintptr_t)ram, permissions, 2, (uintptr_t)permissions, 12) == 5);
        } else {
            assert(bloodx86_engine_snapshot(engine, &view) == 1);
            x64_jit_NativeResult result;
            assert(bloodx86_run_snapshot(&view, &cpu, &local, (uintptr_t)ram,
                   permissions, 2, (uintptr_t)permissions, 12, &result) == 5);
            assert(result.chained == 4);
        }
        assert(_mm_getcsr() == 0x7f81 && cpu.exit_reason == 1 && cpu.insn_count == 18);
        assert(cpu.x[0] == 0x08000001 && cpu.x[1] == 2 && cpu.x[2] == 0x80000080);
        uint64_t stored;
        memcpy(&stored, ram + 4096, sizeof stored);
        assert(stored == 0x88000080 && cpu.x[3] == stored);
        assert(cpu.x[6] == rounding << 22 && !cpu.x[8] && !local.fpcr);
        assert(cpu.x[7] == 0x88000090 && cpu.x[9] == cpu.x[7] && local.fpsr == cpu.x[7]);
        assert(cpu.v_lo[2] == 0x3f800000u + (rounding == 1));
        assert(cpu.v_lo[6] == 0x3f800000u);
    }
    _mm_setcsr(saved);
    assert(bloodx86_engine_stats(engine, &after) == 1);
    assert(after.interp_blocks == before.interp_blocks);
}

int main(void) {
    assert(!blood_thread_enter());
    engine = bloodx86_engine_create(65536, 8, 0);
    assert(engine);
    test_publication();
    test_idle();
    test_shared_snapshot();
    test_host_fp_environment();
    test_structure_faults();
    test_saturation_flags();
    test_fp_control_chain();
    assert(!bloodx86_engine_destroy(engine));
    blood_thread_leave();
    puts("[C-ABI OK] generation, bytes and permissions checked, 4 concurrent readers, MXCSR restored");
}
