#define _GNU_SOURCE
#include "events.h"
#include <string.h>

// The wait list belongs to a guest task. It never maps to a kernel futex
// and never treats an arbitrary guest word as a host synchronization object.
struct bx_waiter {
    struct bx_waiter *next;
    uint64_t addr;
    unsigned width, thread;
    bool ready;
};

static int wait_word(struct bx_process *p, uint64_t addr, unsigned width, uint64_t expected,
                     uint64_t deadline) {
    if ((width != 4 && width != 8) || (addr & (width - 1))) return 22;
    if (!bx_access(p, addr, width, BX_R)) return 14;
    uint64_t value = 0;
    memcpy(&value, p->ram + addr, width);
    if (value != (width == 4 ? (uint32_t)expected : expected)) return 0;
    struct bx_task *t = p->task;
    struct bx_waiter w = {.addr = addr, .width = width, .thread = p->port};
    struct bx_waiter **link = &t->waiters;
    while (*link) link = &(*link)->next;
    *link = &w;
    int err = 0;
    while (!w.ready) {
        if (t->stopping || (p->pending & ~p->sigmask)) { err = 4; break; }
        if (bx_deadline_elapsed(deadline)) { err = 60; break; }
        bx_event_wait(p, deadline);
        if (!bx_access(p, addr, width, BX_R)) { err = 14; break; }
    }
    link = &t->waiters;
    while (*link != &w) link = &(*link)->next;
    *link = w.next;
    return err;
}

static int wake(struct bx_process *p, uint64_t addr, unsigned width, bool all, uint32_t port) {
    if ((width != 4 && width != 8) || (addr & (width - 1))) return 22;
    if (!bx_access(p, addr, width, BX_R)) return 14;
    bool woke = false;
    for (struct bx_waiter *w = p->task->waiters; w; w = w->next) {
        if (w->ready || w->addr != addr || w->width != width || (port && port != w->thread)) continue;
        w->ready = woke = true;
        if (!all) break;
    }
    if (woke) pthread_cond_broadcast(&p->task->change);
    return woke ? 0 : 2;
}

int bx_ulock_trap(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    unsigned flags = x[0], op = flags & 255;
    uint64_t addr = bx_strip(x[1]), deadline = UINT64_MAX;
    unsigned width = op >= 4 ? 8 : 4;
    int err = 0;
    if (!op || op > 6) err = 22;
    else if (nr == 516)
        err = wake(p, addr, width, flags & 0x100, flags & 0x200 ? x[2] : 0);
    else {
        uint64_t timeout = nr == 515 ? (uint64_t)(uint32_t)x[3] * 1000 : x[3];
        if (timeout) deadline = (flags & 0x02000000) ? timeout : bx_after_ns(timeout);
        err = wait_word(p, addr, width, x[2], deadline);
    }
    if (err && (flags & 0x01000000)) { *out = -(int64_t)err; return 0; }
    return err;
}

int bx_ulock_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]);
    int err;
    if (nr <= BX___ulock_wake)
        err = bx_ulock_trap(p, nr == BX___ulock_wait ? 515 : nr == BX___ulock_wait2 ? 544 : 516, x, out);
    else if (nr == BX_os_sync_wake_by_address_any || nr == BX_os_sync_wake_by_address_all)
        err = wake(p, a, x[1], nr == BX_os_sync_wake_by_address_all, 0);
    else {
        uint64_t deadline = UINT64_MAX;
        if (nr == BX_os_sync_wait_on_address_with_timeout) deadline = bx_after_ns(x[5]);
        else if (nr == BX_os_sync_wait_on_address_with_deadline) {
            if (x[4] == 32) deadline = x[5];
            else if (x[4] == 33) deadline = bx_when(x[5], CLOCK_BOOTTIME);
            else return bx_errno(p, out, 22);
        }
        err = wait_word(p, a, x[2], x[1], deadline);
    }
    return err ? bx_errno(p, out, err) : -1;
}
