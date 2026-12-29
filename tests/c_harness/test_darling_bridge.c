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

int main(void) {
    assert(blood_thread_enter() == 0);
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
