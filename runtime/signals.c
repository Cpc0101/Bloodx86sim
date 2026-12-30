#define _GNU_SOURCE
#include "events.h"
#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// Darwin ARM64 ABI values. None of the guest actions, masks, jumps or
// handler pointers are installed in the Linux process.
enum { ONSTACK = 1, RESTART = 2, RESETHAND = 4, NODEFER = 16,
       D_ILL = 4, D_TRAP = 5, D_ABRT = 6, D_BUS = 10, D_SEGV = 11, D_ALRM = 14,
       SS_DISABLED = 4, RED_ZONE = 128, UC_SIZE = 64,
       MC_SIZE = 816, INFO_SIZE = 112, FRAME_SIZE = UC_SIZE + MC_SIZE + INFO_SIZE };
struct alt { uint64_t base, size; uint32_t flags, pad; };
struct context {
    uint32_t onstack, mask;
    struct alt stack;
    uint64_t link, size, mc;
};
struct timeval_guest { int64_t sec; int32_t us, pad; };
struct timer_guest { struct timeval_guest interval, initial; };
struct jump {
    uint64_t callee[12], sp, fp[8];
    uint32_t mask, depth, flags, callbacks, magic;
};
_Static_assert(sizeof(struct context) == 56, "Darwin ucontext");
_Static_assert(sizeof(struct jump) <= 192, "Darwin jmp_buf");

static uint32_t bit(unsigned sig) { return UINT32_C(1) << (sig - 1); }
static bool valid(uint64_t sig) { return sig > 0 && sig < 32; }
static bool ignored(unsigned sig, uint64_t handler) {
    return handler == 1 || (!handler && (sig == 16 || sig == 19 || sig == 20 ||
                                         sig == 23 || sig == 28 || sig == 29));
}

static bool on_alt(struct bx_process *p) {
    return p->alt_size && p->cpu.sp >= p->alt_base && p->cpu.sp - p->alt_base < p->alt_size;
}

static struct alt stack_info(struct bx_process *p) {
    return (struct alt){p->alt_base, p->alt_size, p->alt_size ? (unsigned)on_alt(p) : SS_DISABLED, 0};
}

static void encode_machine(struct bx_process *p, uint64_t *mc, uint64_t far) {
    a64_core_GuestState *s = &p->cpu;
    mc[0] = far;
    memcpy(mc + 2, s->x, sizeof s->x);
    mc[33] = s->sp;
    mc[34] = s->pc;
    mc[35] = s->nzcv;
    for (unsigned i = 0; i < 32; ++i) {
        mc[36 + i * 2] = s->v_lo[i];
        mc[37 + i * 2] = s->v_hi[i];
    }
    mc[100] = (uint64_t)p->local.fpcr << 32 | p->local.fpsr;
}

static int restore(struct bx_process *p) {
    if (!p->depth) return 132;
    struct bx_frame *frame = &p->frames[--p->depth];
    if (frame->aborting) {
        p->task->fatal_signal = D_ABRT;
        return 128 + D_ABRT;
    }
    struct context uc;
    if (!bx_access(p, frame->uc, sizeof uc, BX_R)) return 139;
    memcpy(&uc, p->ram + frame->uc, sizeof uc);
    if (uc.size < MC_SIZE || !bx_access(p, uc.mc, MC_SIZE, BX_R)) return 139;
    uint64_t mc[MC_SIZE / 8];
    memcpy(mc, p->ram + uc.mc, MC_SIZE);
    a64_core_GuestState *s = &p->cpu;
    memcpy(s->x, mc + 2, sizeof s->x);
    s->sp = mc[33];
    s->pc = mc[34];
    s->nzcv = mc[35] & 0xf0000000u;
    for (unsigned i = 0; i < 32; ++i) {
        s->v_lo[i] = mc[36 + 2 * i];
        s->v_hi[i] = mc[37 + 2 * i];
    }
    p->local.fpcr = (mc[100] >> 32) & 0x07f79f00;
    p->local.fpsr = mc[100] & 0xf800009f;
    p->local.width = 0;
    p->sigmask = (frame->restore ? frame->saved_mask : uc.mask) & ~(bit(9) | bit(17));
    return -1;
}

static int deliver(struct bx_process *p, unsigned sig, uint64_t far, bool synchronous) {
    struct bx_action *act = p->task->action + sig;
    a64_core_GuestState *s = &p->cpu;
    if (ignored(sig, act->handler) && !synchronous) return -1;
    if (!act->handler || act->handler == 1 || p->depth == 32 || !p->gateway) {
        p->task->fatal_signal = sig;
        return 128 + sig;
    }
    bool alt = (act->flags & ONSTACK) && p->alt_size && !on_alt(p);
    uint64_t top = alt ? p->alt_base + p->alt_size : s->sp;
    if (top < FRAME_SIZE + RED_ZONE) return 139;
    uint64_t base = (top - FRAME_SIZE - RED_ZONE) & ~UINT64_C(15);
    if ((alt || on_alt(p)) && base < p->alt_base) return 139;
    if (!bx_access(p, base, FRAME_SIZE, BX_W)) return 139;
    struct context uc = {on_alt(p), p->sigmask, stack_info(p), 0, MC_SIZE, base + UC_SIZE};
    memset(p->ram + base, 0, FRAME_SIZE);
    memcpy(p->ram + base, &uc, sizeof uc);
    uint64_t *mc = (uint64_t *)(p->ram + uc.mc);
    encode_machine(p, mc, far);
    uint64_t info = uc.mc + MC_SIZE;
    uint32_t code = synchronous ? (sig == D_SEGV ? 2u : 1u) : 0;
    if (synchronous && (sig == D_BUS || sig == D_SEGV)) {
        // ARM64 exception state, instruction abort vs data abort.
        bool fetch = far == s->pc && !bx_access(p, s->pc, 4, BX_X);
        uint32_t esr = ((fetch ? 0x20u : 0x24u) << 26) | (1u << 25) | (sig == D_SEGV ? 7u : 15u);
        if (!fetch && bx_access(p, s->pc, 4, BX_X)) {
            uint32_t op;
            memcpy(&op, p->ram + s->pc, 4);
            if ((op & 0x0a000000u) == 0x08000000u && !(op & (1u << 22))) esr |= 1u << 6;
        }
        mc[1] = esr;
    }
    uint32_t details[] = {sig, 0, code, bx_pid(p), (uint32_t)getuid()};
    memcpy(p->ram + info, details, sizeof details);
    memcpy(p->ram + info + 24, &far, 8);
    p->frames[p->depth++] = (struct bx_frame){base, p->saved_mask, p->restore_mask, false};
    p->restore_mask = false;
    p->sigmask |= act->mask;
    if (!(act->flags & NODEFER)) p->sigmask |= bit(sig);
    p->sigmask &= ~(bit(9) | bit(17));
    p->local.width = 0;
    s->x[0] = sig;
    s->x[1] = info;
    s->x[2] = base;
    s->x[30] = p->gateway + BX_sigreturn * 8;
    s->sp = base;
    s->pc = act->handler;
    s->exit_reason = BX_NONE;
    if (act->flags & RESETHAND) *act = (struct bx_action){0};
    return -1;
}

unsigned bx_memory_signal(struct bx_process *p, uint64_t address) {
    bool guard = address < p->stack && p->stack - address <= BX_DARWIN_PAGE;
    return guard || (address < p->size && p->pages[address / BX_PAGE]) ? D_BUS : D_SEGV;
}

// Restart the guest wrapper if the signal handler repairs the mapping.
// No guest memory is accessed by a native strlen/memcpy after copyin fails.
int bx_library_fault(struct bx_process *p, uint64_t address) {
    unsigned sig = bx_memory_signal(p, address);
    p->cpu.pc -= 4;
    if (p->sigmask & bit(sig)) { p->task->fatal_signal = sig; return 139; }
    return deliver(p, sig, address, true);
}

int bx_abort_signal(struct bx_process *p, uint64_t *out) {
    p->sigmask &= ~bit(D_ABRT);
    p->pending &= ~bit(D_ABRT);
    if (p->task->action[D_ABRT].handler <= 1) {
        p->task->fatal_signal = D_ABRT;
        return 128 + D_ABRT;
    }
    p->cpu.pc -= 4;
    int rc = deliver(p, D_ABRT, 0, false);
    if (rc < 0) {
        p->frames[p->depth - 1].aborting = true;
        *out = D_ABRT;
    }
    return rc;
}

bool bx_exception(struct bx_process *p) {
    a64_core_GuestState *s = &p->cpu;
    unsigned sig = s->exit_reason == BX_FAULT ? bx_memory_signal(p, s->exit_imm) : s->exit_reason == BX_UNIMPL ? D_ILL :
                   s->exit_reason == BX_BRK ? D_TRAP : 0;
    if (!sig || p->task->action[sig].handler <= 1 || (p->sigmask & bit(sig))) return false;
    if (sig == D_TRAP) s->pc -= 4;
    return deliver(p, sig, s->exit_reason == BX_FAULT ? s->exit_imm : s->pc, true) < 0;
}

void bx_signal_queue(struct bx_process *q, unsigned sig) {
    if (valid(sig) && !ignored(sig, q->task->action[sig].handler)) {
        q->pending |= bit(sig);
        pthread_cond_broadcast(&q->task->change);
    }
}

static uint64_t micros(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void expire(struct bx_process *p) {
    struct bx_task *t = p->task;
    if (!t->timer_due) return;
    uint64_t now = micros();
    if (now < t->timer_due) return;
    if (t->timer_interval) {
        uint64_t skip = (now - t->timer_due) / t->timer_interval;
        t->timer_due += (skip + 1) * t->timer_interval;
    } else t->timer_due = 0;
    bx_signal_queue(p, D_ALRM);
}

// Resume at the guest SVC after its handler returns. Unwind all host-side
// waits and descriptor pins first, so siglongjmp cannot leave them behind.
bool bx_restart(struct bx_process *p, bool always, uint64_t *out) {
    unsigned ready = p->pending & ~p->sigmask;
    if (!ready || p->task->stopping) return false;
    if (!always && !(p->task->action[__builtin_ctz(ready) + 1].flags & RESTART)) return false;
    p->cpu.pc -= 4;
    *out = p->cpu.x[0];
    return true;
}

int bx_signals(struct bx_process *p) {
    if (p->task->family) bx_child_signals(p);
    if (p->task->timer_due) expire(p);
    uint32_t ready = p->pending & ~p->sigmask;
    if (!ready) return -1;
    unsigned sig = __builtin_ctz(ready) + 1;
    p->pending &= ~bit(sig);
    return deliver(p, sig, 0, false);
}

// Wake blocked guest operations at the earlier of their own deadline or
// the task's real-time timer. A timeout for a timer is not a user timeout.
int bx_wait(struct bx_process *p, const struct timespec *deadline) {
    struct bx_task *t = p->task;
    struct timespec until;
    bool timer = false;
    if (t->timer_due) {
        uint64_t now = micros();
        if (now >= t->timer_due) { expire(p); return 0; }
        uint64_t delta = t->timer_due - now;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += delta / 1000000;
        until.tv_nsec += (delta % 1000000) * 1000;
        if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
        if (!deadline || until.tv_sec < deadline->tv_sec ||
            (until.tv_sec == deadline->tv_sec && until.tv_nsec < deadline->tv_nsec)) {
            deadline = &until;
            timer = true;
        }
    }
    // A fork child cannot signal its parent's task-private condvar. Only
    // opt-in multiprocess tasks need to check remote pipes and mailboxes.
    struct timespec poll_at;
    bool polling = false;
    if (t->family) {
        clock_gettime(CLOCK_REALTIME, &poll_at);
        poll_at.tv_nsec += 2000000;
        if (poll_at.tv_nsec >= 1000000000) { ++poll_at.tv_sec; poll_at.tv_nsec -= 1000000000; }
        if (!deadline || poll_at.tv_sec < deadline->tv_sec ||
            (poll_at.tv_sec == deadline->tv_sec && poll_at.tv_nsec < deadline->tv_nsec)) {
            deadline = &poll_at;
            polling = true;
        }
    }
    // Arm once when the task becomes quiet. No extra thread, recurring
    // timer or per-instruction clock read. Any guest dispatch disarms it.
    struct timespec trim_at;
    bool trimming = false;
    if (t->idle.interval && !t->stopping && t->idle.deadline != UINT64_MAX) {
        uint64_t now = bx_clock_ns(CLOCK_MONOTONIC);
        if (!t->idle.deadline) t->idle.deadline = now + t->idle.interval;
        if (now >= t->idle.deadline) bx_jit_trim(p);
        else {
            uint64_t delta = t->idle.deadline - now;
            clock_gettime(CLOCK_REALTIME, &trim_at);
            trim_at.tv_sec += delta / BX_NS;
            trim_at.tv_nsec += delta % BX_NS;
            if (trim_at.tv_nsec >= BX_NS) { ++trim_at.tv_sec; trim_at.tv_nsec -= BX_NS; }
            if (!deadline || trim_at.tv_sec < deadline->tv_sec ||
                (trim_at.tv_sec == deadline->tv_sec && trim_at.tv_nsec < deadline->tv_nsec)) {
                deadline = &trim_at;
                trimming = true;
            }
        }
    }
    int rc = deadline ? pthread_cond_timedwait(&t->change, &t->gate, deadline) :
                        pthread_cond_wait(&t->change, &t->gate);
    if (t->family) bx_child_signals(p);
    if (trimming && rc == ETIMEDOUT) {
        if (!t->stopping && t->idle.deadline && bx_deadline_elapsed(t->idle.deadline))
            bx_jit_trim(p);
        return 0; // internal wakeup, not a timeout of the guest operation
    }
    if (polling && rc == ETIMEDOUT) return 0;
    if (timer && rc == ETIMEDOUT) { expire(p); return 0; }
    return rc;
}

static int suspend_until_signal(struct bx_process *p, uint64_t addr, uint64_t *out) {
    if (addr && !bx_access(p, addr, 4, BX_R)) return bx_errno(p, out, 14);
    struct bx_task *t = p->task;
    p->restore_mask = true;
    p->saved_mask = p->sigmask;
    if (addr) memcpy(&p->sigmask, p->ram + addr, 4);
    p->sigmask &= ~(bit(9) | bit(17));
    while (!t->stopping && !(p->pending & ~p->sigmask)) {
        bx_wait(p, NULL);
    }
    return bx_errno(p, out, 4);
}

static struct timeval_guest us_to_time(uint64_t v) {
    return (struct timeval_guest){v / 1000000, v % 1000000, 0};
}

static bool time_to_us(struct timeval_guest v, uint64_t *result) {
    if (v.sec < 0 || v.sec > INT32_MAX || v.us < 0 || v.us >= 1000000) return false;
    *result = (uint64_t)v.sec * 1000000 + v.us;
    return true;
}

static int timer_call(struct bx_process *p, enum call nr, uint64_t a, uint64_t b,
                      uint64_t c, uint64_t *out) {
    struct bx_task *t = p->task;
    uint64_t now = micros();
    uint64_t remain = t->timer_due > now ? t->timer_due - now : 0;
    if (nr == BX_alarm) {
        *out = (remain + 999999) / 1000000;
        t->timer_due = a ? now + (uint32_t)a * UINT64_C(1000000) : 0;
        t->timer_interval = 0;
    } else {
        if (a) return bx_errno(p, out, 22);
        uint64_t old = nr == BX_getitimer ? b : c;
        struct timer_guest before = {us_to_time(t->timer_interval), us_to_time(remain)};
        if (old && !bx_access(p, old, sizeof before, BX_W)) return bx_errno(p, out, 14);
        if (nr == BX_setitimer) {
            struct timer_guest after;
            if (!bx_access(p, b, sizeof after, BX_R)) return bx_errno(p, out, 14);
            memcpy(&after, p->ram + b, sizeof after);
            uint64_t first, interval;
            if (!time_to_us(after.interval, &interval) || !time_to_us(after.initial, &first))
                return bx_errno(p, out, 22);
            t->timer_interval = interval;
            t->timer_due = first ? now + first : 0;
        }
        if (old) memcpy(p->ram + old, &before, sizeof before);
    }
    pthread_cond_broadcast(&t->change);
    return -1;
}

static int jump_call(struct bx_process *p, enum call nr, uint64_t a, uint64_t b, uint64_t *out) {
    bool save = nr == BX_setjmp || nr == BX__setjmp || nr == BX_sigsetjmp;
    struct jump j = {0};
    if (!bx_access(p, a, sizeof j, save ? BX_W : BX_R)) return 139;
    if (save) {
        memcpy(j.callee, p->cpu.x + 19, sizeof j.callee);
        j.sp = p->cpu.sp;
        memcpy(j.fp, p->cpu.v_lo + 8, sizeof j.fp);
        j.mask = p->sigmask;
        j.flags = nr == BX_setjmp || (nr == BX_sigsetjmp && b);
        j.depth = p->depth;
        j.callbacks = p->callbacks;
        j.magic = 0x424a554d;
        memcpy(p->ram + a, &j, sizeof j);
        return -1;
    }
    memcpy(&j, p->ram + a, sizeof j);
    if (j.magic != 0x424a554d || j.depth > p->depth || j.callbacks > p->callbacks) return 134;
    memcpy(p->cpu.x + 19, j.callee, sizeof j.callee);
    memcpy(p->cpu.v_lo + 8, j.fp, sizeof j.fp);
    p->cpu.sp = j.sp;
    p->cpu.pc = p->cpu.x[30];
    p->depth = j.depth;
    if (j.flags && nr != BX__longjmp) p->sigmask = j.mask & ~(bit(9) | bit(17));
    p->local.width = 0;
    *out = (uint32_t)b ? (uint32_t)b : 1;
    if (p->callbacks == j.callbacks) return -1;
    p->unwind = j.callbacks;
    p->cpu.x[0] = *out;
    return BX_UNWIND;
}

int bx_signal_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]), c = bx_strip(x[2]);
    switch (nr) {
    case BX_signal: case BX_sigaction: {
        if (!valid(a) || a == 9 || a == 17) return bx_errno(p, out, 22);
        struct bx_action *action = p->task->action + a;
        struct bx_action old = *action, next = old;
        if (nr == BX_signal) {
            next = (struct bx_action){b, 0, RESTART};
            *out = old.handler;
        } else {
            if (b) {
                if (!bx_access(p, b, sizeof next, BX_R)) return bx_errno(p, out, 14);
                memcpy(&next, p->ram + b, sizeof next);
            }
            if (c) {
                if (!bx_access(p, c, sizeof old, BX_W)) return bx_errno(p, out, 14);
                memcpy(p->ram + c, &old, sizeof old);
            }
        }
        if (next.handler > 1 && ((next.handler & 3) || !bx_access(p, next.handler, 4, BX_X)))
            return bx_errno(p, out, 22);
        *action = next;
        break;
    }
    case BX_sigaltstack: {
        struct alt old = stack_info(p), next;
        if (b && !bx_access(p, b, sizeof old, BX_W)) return bx_errno(p, out, 14);
        if (a) {
            if (!bx_access(p, a, sizeof next, BX_R)) return bx_errno(p, out, 14);
            if (on_alt(p)) return bx_errno(p, out, 1);
            memcpy(&next, p->ram + a, sizeof next);
            if (next.flags & SS_DISABLED) next = (struct alt){0};
            else if (next.size < 32768 || !bx_access(p, next.base, next.size, BX_R | BX_W))
                return bx_errno(p, out, 12);
            p->alt_base = next.base;
            p->alt_size = next.size;
        }
        if (b) memcpy(p->ram + b, &old, sizeof old);
        break;
    }
    case BX_sigpending:
        if (!bx_access(p, a, 4, BX_W)) return bx_errno(p, out, 14);
        memcpy(p->ram + a, &p->pending, 4);
        break;
    case BX_sigsuspend: case BX_pause:
        return suspend_until_signal(p, nr == BX_pause ? 0 : a, out);
    case BX_kill: case BX_raise: case BX_pthread_kill: {
        unsigned sig = nr == BX_raise ? a : b;
        struct bx_process *q = nr == BX_pthread_kill ? bx_find_thread(p, a, false) : p;
        if (nr == BX_kill && (uint32_t)a != bx_pid(p)) {
            int rc = bx_child_kill(p, a, sig);
            return rc ? bx_errno(p, out, rc) : -1;
        }
        int err = !q || q->finished ? 3 : sig && !valid(sig) ? 22 : 0;
        if (err && nr == BX_kill) return bx_errno(p, out, err);
        if (err) *out = err;
        else bx_signal_queue(q, sig);
        break;
    }
    case BX_setitimer: case BX_getitimer: case BX_alarm: return timer_call(p, nr, a, b, c, out);
    case BX_setjmp: case BX__setjmp: case BX_sigsetjmp:
    case BX_longjmp: case BX__longjmp: case BX_siglongjmp: return jump_call(p, nr, a, b, out);
    case BX_sigreturn: {
        int result = restore(p);
        *out = x[0];
        return result;
    }
    case BX_qsort: return bx_qsort(p, a, x[1], x[2], bx_strip(x[3]));
    default: return 132;
    }
    return -1;
}
