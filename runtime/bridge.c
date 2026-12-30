// An optional host-only invocation scope. None of these pointers are
// guest imports. The task gate is held throughout a ready callback except
// during normal scheduling inside a nested guest invocation.
#include "loader.h"
#include <errno.h>
#include <string.h>

// Upstream revisions refer to .x86t and binary patches specific to that
// runtime. Blood uses .baot and does not apply those binary patches.
const uint64_t x86sim_a64_key_scheme = 0;
const uint64_t x86sim_a64_dyld_patches = 0;

struct scope {
    struct bx_process *p;
    int status;
    bool entering;
};

static _Thread_local struct scope *current;

int bx_ready(struct bx_process *p, int (*ready)(void *), void *context) {
    if (!ready) return -1;
    struct scope s = {.p = p, .status = -1}, *saved = current;
    current = &s;
    int code = ready(context);
    current = saved;
    if (s.status >= 0) return s.status;
    if (!code) return -1;
    return code > 0 && code <= 255 ? code : 126;
}

uint64_t bloodx86_guest_address(const char *name) {
    if (!current || current->entering || current->status >= 0 || !name || !*name) return 0;
    return bx_lookup(current->p->loader, NULL, name, false);
}

int bloodx86_guest_invoke(uint64_t pc, const uint64_t words[8], const uint64_t fp[8],
                          struct bx_native_result *out) {
    if (!out) return EINVAL;
    *out = (struct bx_native_result){0};
    struct scope *s = current;
    if (!s || s->entering || s->status >= 0) return EPERM;
    struct bx_process *p = s->p;
    if (!words || !fp || (pc & 3) || !bx_access(p, pc, 4, BX_X) || p->callbacks >= 16)
        return EINVAL;
    a64_core_GuestState saved = p->cpu;
    a64_core_CpuLocal local = p->local;
    memcpy(p->cpu.x, words, 8 * sizeof *words);
    memcpy(p->cpu.v_lo, fp, 8 * sizeof *fp);
    memset(p->cpu.v_hi, 0, 8 * sizeof *fp);
    p->cpu.x[30] = 0;
    p->cpu.pc = pc;
    ++p->callbacks;
    s->entering = true;
    int rc = bx_execute(p);
    s->entering = false;
    --p->callbacks;
    if (p->cpu.exit_reason != BX_HALT || p->task->stopping) {
        // A guest exit, exception or non-local transfer cannot return into
        // a native frame as an ordinary value or resume the original main.
        s->status = rc < 0 ? 126 : rc;
        return ECANCELED;
    }
    *out = (struct bx_native_result){p->cpu.x[0], p->cpu.x[1], p->cpu.v_lo[0], p->cpu.v_lo[1]};
    saved.insn_count = p->cpu.insn_count;
    p->cpu = saved;
    p->local = local;
    return 0;
}

int a64_gbt_dump(void) {
    return current && !current->entering ? bx_guest_dump(current->p) : -1;
}
