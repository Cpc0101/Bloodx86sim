#include "internal.h"

// Re-enter the guest without jumping to an untrusted host function. A
// non-local exit can unwind the nested calls up to the matching guest frame.
int bx_callback(struct bx_process *p, uint64_t fn, uint64_t a, uint64_t b, uint64_t *result) {
    if ((fn & 3) || !bx_access(p, fn, 4, BX_X) || p->callbacks >= 16) return 139;
    a64_core_GuestState saved = p->cpu;
    p->cpu.pc = fn;
    p->cpu.x[0] = a;
    p->cpu.x[1] = b;
    p->cpu.x[30] = 0;
    ++p->callbacks;
    int code = bx_execute(p);
    --p->callbacks;
    if (code == BX_UNWIND || p->cpu.exit_reason != BX_HALT) return code;
    *result = p->cpu.x[0];
    saved.insn_count = p->cpu.insn_count;
    p->cpu = saved;
    return -1;
}

static bool swap(struct bx_process *p, uint64_t a, uint64_t b, uint64_t len) {
    if (!bx_access(p, a, len, BX_R | BX_W) || !bx_access(p, b, len, BX_R | BX_W)) return false;
    for (uint64_t i = 0; i < len; ++i) {
        uint8_t tmp = p->ram[a + i];
        p->ram[a + i] = p->ram[b + i];
        p->ram[b + i] = tmp;
    }
    return true;
}

// In-place heapsort bounds guest callback count and requires no auxiliary
// guest allocation, even with an inconsistent comparison function.
static int sink(struct bx_process *p, uint64_t addr, uint64_t root, uint64_t n,
                uint64_t size, uint64_t cmp) {
    while (root < n / 2) {
        uint64_t child = root * 2 + 1, value;
        if (child + 1 < n) {
            int rc = bx_callback(p, cmp, addr + child * size, addr + (child + 1) * size, &value);
            if (rc >= 0) return rc;
            if ((int32_t)value < 0) ++child;
        }
        int rc = bx_callback(p, cmp, addr + root * size, addr + child * size, &value);
        if (rc >= 0) return rc;
        if ((int32_t)value >= 0) break;
        if (!swap(p, addr + root * size, addr + child * size, size)) return 139;
        root = child;
    }
    return -1;
}

int bx_qsort(struct bx_process *p, uint64_t addr, uint64_t n, uint64_t size, uint64_t cmp) {
    if (n < 2 || !size) return -1;
    if (n > UINT64_MAX / size || !bx_access(p, addr, n * size, BX_R | BX_W)) return 139;
    for (uint64_t i = n / 2; i; --i) {
        int rc = sink(p, addr, i - 1, n, size, cmp);
        if (rc >= 0) return rc;
    }
    for (uint64_t i = n - 1; i; --i) {
        if (!swap(p, addr, addr + i * size, size)) return 139;
        int rc = sink(p, addr, 0, i, size, cmp);
        if (rc >= 0) return rc;
    }
    return -1;
}
