// Native Linux C integration harness verifying Darling-compatible C-ABI linking
// against `target/libblood_arm64jit.so` + auto-generated `target/blood_arm64jit.h`.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "blood_arm64jit.h"

static void put_u32(uint8_t *buf, size_t off, uint32_t v) {
    buf[off + 0] = (uint8_t)(v & 0xffu);
    buf[off + 1] = (uint8_t)((v >> 8) & 0xffu);
    buf[off + 2] = (uint8_t)((v >> 16) & 0xffu);
    buf[off + 3] = (uint8_t)((v >> 24) & 0xffu);
}

// A failed guest access must neither touch the canary nor commit writeback.
static void check_faults(void) {
    const uint32_t instructions[] = {
        0xa8810820, // STP X0, X2, [X1], #16
        0xf8008c20, // STR X0, [X1, #8]!
        0x3dc00020, // LDR Q0, [X1]
        0xa8c10820, // LDP X0, X2, [X1], #16
    };
    for (unsigned i = 0; i < sizeof(instructions)/sizeof(*instructions); ++i) {
        uint64_t h = bloodx86_engine_create(65536, 8, 0);
        assert(h);
        uint32_t ram[20] = {0xd28000e0, instructions[i], 0xd65f03c0}; // MOV X0,#7
        memset(ram + 14, 0xa5, 24);
        a64_core_GuestState cpu = {0};
        cpu.x[1] = 56;
        assert(bloodx86_engine_run(h, &cpu, (uint8_t *)ram, 64, (uintptr_t)ram, 2) == 1);
        assert(cpu.exit_reason == 6 && cpu.pc == 4 && cpu.insn_count == 1);
        assert(cpu.exit_imm == (i == 1 ? 64 : 56));
        assert(cpu.x[1] == 56 && cpu.x[0] == 7);
        for (int j = 14; j < 20; ++j) assert(ram[j] == 0xa5a5a5a5u);
        cpu.pc = 0;
        cpu.x[1] = 0xab00000000000030ULL;
        assert(bloodx86_engine_run(h, &cpu, (uint8_t *)ram, 64, (uintptr_t)ram, 2) == 1);
        assert(cpu.exit_reason == 1);
        if (i == 0) assert(ram[12] == 7 && cpu.x[1] == 0xab00000000000040ULL);
        if (i == 1) assert(ram[14] == 7 && cpu.x[1] == 0xab00000000000038ULL);
        if (i == 2) assert(cpu.v_hi[0] == 0xa5a5a5a5a5a5a5a5ULL);
        if (i == 3) assert(cpu.x[2] == 0xa5a5a5a5a5a5a5a5ULL);
        assert(bloodx86_engine_destroy(h) == 0);
    }
}

// Checked execution enforces permissions both on cold interpreter paths and
// native code, including direct chaining and unaligned accesses across pages.
static void check_page_protection(void) {
    uint8_t ram[12288] = {0};
    uint8_t pages[3] = {5, 3, 1};
    put_u32(ram, 0, 0xa8810820); // STP X0, X2, [X1], #16
    put_u32(ram, 4, 0xd65f03c0);
    put_u32(ram, 4092, 0xd2800020); // MOV X0,#1 at end of page
    put_u32(ram, 4096, 0xd65f03c0);
    for (unsigned cold = 0; cold < 2; ++cold) {
        uint64_t h = bloodx86_engine_create(65536, 10, cold ? 100 : 0);
        assert(h);
        for (int i = 0; i < 2; ++i) {
            a64_core_GuestState cpu = {0};
            memset(ram + 8184, 0xa5, 16);
            cpu.x[1] = 8184;
            pages[2] = 1;
            assert(bloodx86_engine_run_mapped(h, &cpu, ram, sizeof ram, (uintptr_t)ram,
                                              pages, 3, (uintptr_t)pages, 4) == 1);
            assert(cpu.exit_reason == 6 && cpu.exit_imm == 8184 && cpu.x[1] == 8184);
            for (int j = 8184; j < 8200; ++j) assert(ram[j] == 0xa5);
            pages[2] = 3;
            assert(bloodx86_engine_run_mapped(h, &cpu, ram, sizeof ram, (uintptr_t)ram,
                                              pages, 3, (uintptr_t)pages, 4) == 1);
            assert(cpu.exit_reason == 1 && cpu.x[1] == 8200);
            for (int j = 8184; j < 8200; ++j) assert(ram[j] == 0);
            // Populate dispatch, then revoke execute permission. A direct
            // successor must recheck the table even on a hot chain.
            pages[1] = 5;
            cpu.pc = 4092;
            assert(bloodx86_engine_run_mapped(h, &cpu, ram, sizeof ram, (uintptr_t)ram,
                                              pages, 3, (uintptr_t)pages, 4) > 0);
            assert(cpu.exit_reason == 1 && cpu.x[0] == 1);
            pages[1] = 3;
            cpu.pc = 4092;
            assert(bloodx86_engine_run_mapped(h, &cpu, ram, sizeof ram, (uintptr_t)ram,
                                              pages, 3, (uintptr_t)pages, 4) == 1);
            assert(cpu.exit_reason == 6 && cpu.exit_imm == 4096 && cpu.pc == 4096);
        }
        assert(!bloodx86_engine_destroy(h));
    }
}

int main(void) {
    assert(blood_thread_enter() == 0);
    check_faults();
    check_page_protection();
    assert(bloodx86_key_scheme() == 1);
    assert(bloodx86_guest_state_size() == sizeof(a64_core_GuestState));

    uint64_t handle = bloodx86_engine_create(1024u * 1024u, 12u, 0u);
    assert(handle != 0);

    // ARM64 program: sum(1..=100000) = 5000050000
    uint8_t mem[4096];
    memset(mem, 0, sizeof(mem));
    put_u32(mem, 0,  0xd2800000u); // MOVZ X0, #0
    put_u32(mem, 4,  0xd2986a01u); // MOVZ X1, #50000
    put_u32(mem, 8,  0x8b010021u); // ADD  X1, X1, X1  (100000)
    put_u32(mem, 12, 0x8b010000u); // ADD  X0, X0, X1
    put_u32(mem, 16, 0xf1000421u); // SUBS X1, X1, #1
    put_u32(mem, 20, 0x54ffffc1u); // B.NE -8
    put_u32(mem, 24, 0xd65f03c0u); // RET

    a64_core_GuestState st;
    memset(&st, 0, sizeof(st));

    uint64_t blocks = bloodx86_engine_run(handle, &st, mem, sizeof(mem), (uint64_t)(uintptr_t)mem, 1000u);
    assert(blood_last_trap_code() == 0);
    assert(blocks >= 2);
    assert(st.exit_reason == 1); // EXIT_HALT
    assert(st.x[0] == 5000050000ULL);
    assert(st.x[1] == 0ULL);

    uint64_t freed = bloodx86_engine_trim_idle(handle);
    assert(freed > 0);
    assert(bloodx86_engine_destroy(handle) == 0);
    blood_thread_leave();

    printf("[C-ABI OK] libblood_arm64jit.so executed ARM64 sum(1..100000) = %llu, trimmed %llu KiB\n",
           (unsigned long long)st.x[0], (unsigned long long)(freed / 1024u));
    return 0;
}
