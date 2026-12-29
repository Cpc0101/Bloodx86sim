#define _GNU_SOURCE
#include "events.h"
#include <stdlib.h>
#include <string.h>

// Dispatch handles name task-private metadata. A scheduled function always
// enters through a normal guest thread and the ARM64 execution loop.
enum { SEM = 1, GROUP, SERIAL, TIMER, LIMIT = 256, HANDLE_OFFSET = 4096 };
struct object {
    uint64_t count, context, callback, start, interval, issued, turn;
    unsigned kind, refs, waits, suspended;
    bool cancelled, active;
};
struct bx_events { struct object slot[LIMIT]; };

static uint64_t system_data(struct bx_process *p) { return p->gateway + BX_DARWIN_PAGE; }

static struct object *get(struct bx_process *p, uint64_t id) {
    uint64_t offset = id - system_data(p) - HANDLE_OFFSET;
    if (offset % 8 || offset / 8 >= LIMIT || !p->task->events) return NULL;
    struct object *o = p->task->events->slot + offset / 8;
    return o->refs ? o : NULL;
}

static uint64_t make(struct bx_process *p, unsigned kind, uint64_t count) {
    struct bx_task *t = p->task;
    if (!t->events) t->events = calloc(1, sizeof *t->events);
    if (!t->events) return 0;
    for (unsigned i = 0; i < LIMIT; ++i) {
        struct object *o = t->events->slot + i;
        if (o->refs) continue;
        *o = (struct object){.kind = kind, .refs = 1, .count = count,
                             .suspended = kind == TIMER, .start = UINT64_MAX};
        return system_data(p) + HANDLE_OFFSET + 8 * i;
    }
    return 0;
}

static bool queue(struct bx_process *p, uint64_t id) {
    struct object *o = get(p, id);
    return id == system_data(p) + BX_GLOBAL_QUEUE || (o && o->kind == SERIAL);
}

static uint64_t encode_time(uint64_t start, int64_t delta, bool wall) {
    if (start == UINT64_MAX) return UINT64_MAX;
    bool continuous = (start >> 62) == 2;
    wall |= (start >> 62) == 3;
    uint64_t value = wall ? -start : start & ~(UINT64_C(1) << 63);
    if (!value) value = bx_clock_ns(wall ? CLOCK_REALTIME : continuous ? CLOCK_BOOTTIME : CLOCK_MONOTONIC);
    __int128 next = (__int128)value + delta;
    if (next >= (UINT64_C(1) << 62)) return UINT64_MAX;
    if (next < 2) next = 2;
    if (wall) return -(uint64_t)next;
    return ((uint64_t)continuous << 63) | (uint64_t)next;
}

static uint64_t decode_time(uint64_t t) {
    if (t == UINT64_MAX || t < (UINT64_C(1) << 63)) return t;
    if ((t >> 62) == 3) return bx_when(-t, CLOCK_REALTIME);
    return bx_when(t & ~(UINT64_C(1) << 63), CLOCK_BOOTTIME);
}

static uint64_t wait_object(struct bx_process *p, struct object *o, uint64_t deadline) {
    ++o->refs;
    ++o->waits;
    bool ready;
    for (;;) {
        ready = o->kind == GROUP ? o->count == 0 : o->count != 0;
        if (ready || p->task->stopping || bx_deadline_elapsed(deadline)) break;
        bx_event_wait(p, deadline);
    }
    if (ready && o->kind == SEM) --o->count;
    --o->waits;
    --o->refs;
    return ready ? 0 : 49;
}

static void notify(struct bx_process *p) { pthread_cond_broadcast(&p->task->change); }

static int invoke(struct bx_process *p, struct object *q, uint64_t ticket, uint64_t fn, uint64_t arg) {
    if (q) {
        if (ticket == UINT64_MAX) ticket = q->issued++;
        while (!p->task->stopping && ticket != q->turn) bx_wait(p, NULL);
    }
    uint64_t ignored;
    int rc = p->task->stopping ? -1 : bx_callback(p, fn, arg, 0, &ignored);
    if (q) { ++q->turn; notify(p); }
    return rc;
}

static int run_timer(struct bx_process *p, struct object *o, struct object *q) {
    int rc = -1;
    while (!o->cancelled && !p->task->stopping) {
        if (o->suspended || !o->callback || o->start == UINT64_MAX) bx_wait(p, NULL);
        else if (!bx_deadline_elapsed(o->start)) bx_event_wait(p, o->start);
        else {
            if (o->interval == 0 || o->interval == UINT64_MAX) o->start = UINT64_MAX;
            else {
                uint64_t elapsed = bx_clock_ns(CLOCK_MONOTONIC) - o->start;
                o->start = bx_after_ns(o->interval - elapsed % o->interval);
            }
            rc = invoke(p, q, UINT64_MAX, o->callback, o->context);
            if (rc >= 0) break;
        }
    }
    o->active = false;
    return rc;
}

int bx_perform_work(struct bx_process *p) {
    struct bx_work job = p->work;
    struct object *q = get(p, job.queue), *o = get(p, job.owner);
    int rc;
    if (o && o->kind == TIMER) rc = run_timer(p, o, q);
    else {
        if (o && job.notify) wait_object(p, o, UINT64_MAX);
        while (!p->task->stopping && !bx_deadline_elapsed(job.when)) bx_event_wait(p, job.when);
        rc = invoke(p, q, job.ticket, p->cpu.pc, p->cpu.x[0]);
        if (o && !job.notify && o->count) --o->count;
    }
    if (q) --q->refs;
    if (o && --o->refs == 1 && o->kind == TIMER) o->active = false;
    notify(p);
    if (rc < 0) p->thread_exit = true;
    return rc;
}

static int schedule(struct bx_process *p, uint64_t id, uint64_t fn, uint64_t arg,
                    uint64_t when, uint64_t owner, bool on_empty) {
    if (!queue(p, id)) return 134;
    struct object *q = get(p, id), *o = get(p, owner);
    bool fifo = q && !when && !on_empty && (!o || o->kind != TIMER);
    struct bx_work job = {.queue = id, .owner = owner, .when = when, .notify = on_empty,
                          .ticket = fifo ? q->issued : UINT64_MAX};
    if (bx_spawn(p, 0, 0, fn, arg, &job)) return 126;
    if (fifo) ++q->issued;
    if (q) ++q->refs;
    if (o) {
        ++o->refs;
        if (o->kind == GROUP && !on_empty) ++o->count;
        if (o->kind == TIMER) o->active = true;
    }
    return -1;
}

static int source_call(struct bx_process *p, enum call nr, struct object *o, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    if (!o || o->kind != TIMER) return 134;
    switch (nr) {
    case BX_dispatch_source_set_timer:
        o->start = decode_time(x[1]);
        o->interval = x[2];
        break;
    case BX_dispatch_source_set_event_handler_f:
        if (x[1] && !bx_access(p, x[1], 4, BX_X)) return 139;
        o->callback = x[1];
        break;
    case BX_dispatch_source_cancel: o->cancelled = true; break;
    case BX_dispatch_source_testcancel: *out = o->cancelled; break;
    case BX_dispatch_suspend: ++o->suspended; break;
    case BX_dispatch_resume:
        if (!o->suspended) return 134;
        --o->suspended;
        break;
    case BX_dispatch_activate: o->suspended = 0; break;
    default: return 132;
    }
    notify(p);
    if (!o->active && !o->suspended && !o->cancelled && o->callback)
        return schedule(p, o->count, o->callback, 0, 0, x[0], false);
    return -1;
}

int bx_dispatch_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = x[0], b = x[1];
    struct object *o = get(p, a);
    switch (nr) {
    case BX_dispatch_get_global_queue:
        if (!(b & ~6u)) *out = system_data(p) + BX_GLOBAL_QUEUE;
        break;
    case BX_dispatch_queue_create:
        if (!b) *out = make(p, SERIAL, 0);
        break;
    case BX_dispatch_time: *out = encode_time(a, b, false); break;
    case BX_dispatch_walltime:
        if (a) {
            struct timespec ts;
            if (!bx_access(p, bx_strip(a), sizeof ts, BX_R)) return 139;
            memcpy(&ts, p->ram + bx_strip(a), sizeof ts);
            if ((unsigned long)ts.tv_nsec >= BX_NS || (uint64_t)ts.tv_sec >= (UINT64_C(1)<<62) / BX_NS)
                return 134;
            a = -((uint64_t)ts.tv_sec * BX_NS + ts.tv_nsec);
        }
        *out = encode_time(a, b, true);
        break;
    case BX_dispatch_semaphore_create:
        if ((int64_t)a >= 0) *out = make(p, SEM, a);
        break;
    case BX_dispatch_group_create: *out = make(p, GROUP, 0); break;
    case BX_dispatch_group_enter: case BX_dispatch_semaphore_signal:
        if (!o || o->kind != (nr == BX_dispatch_group_enter ? GROUP : SEM) || o->count == INT64_MAX)
            return 134;
        if (o->kind == SEM && o->waits > o->count) *out = 1;
        ++o->count;
        notify(p);
        break;
    case BX_dispatch_group_leave:
        if (!o || o->kind != GROUP || !o->count) return 134;
        --o->count;
        notify(p);
        break;
    case BX_dispatch_group_wait: case BX_dispatch_semaphore_wait:
        if (!o || o->kind != (nr == BX_dispatch_group_wait ? GROUP : SEM)) return 134;
        *out = wait_object(p, o, decode_time(b));
        break;
    case BX_dispatch_after_f: return schedule(p, b, x[3], x[2], decode_time(a), 0, false);
    case BX_dispatch_async_f: return schedule(p, a, x[2], b, 0, 0, false);
    case BX_dispatch_sync_f:
        if (!queue(p, a)) return 134;
        if (o) ++o->refs;
        {
            int rc = invoke(p, o, UINT64_MAX, x[2], b);
            if (o) --o->refs;
            return rc;
        }
    case BX_dispatch_group_async_f: case BX_dispatch_group_notify_f:
        if (!o || o->kind != GROUP) return 134;
        return schedule(p, b, x[3], x[2], 0, a, nr == BX_dispatch_group_notify_f);
    case BX_dispatch_retain: case BX_dispatch_release:
        if (a == system_data(p) + BX_GLOBAL_QUEUE) break;
        if (!o) return 134;
        if (nr == BX_dispatch_retain) {
            if (o->refs >= INT32_MAX) return 134;
            ++o->refs;
        } else if (--o->refs == 1 && o->kind == TIMER && o->active) {
            o->cancelled = true;
            notify(p);
        }
        break;
    case BX_dispatch_source_create:
        if (a == system_data(p) + BX_TIMER_TYPE && !b && queue(p, x[3])) *out = make(p, TIMER, x[3]);
        break;
    case BX_dispatch_set_context: case BX_dispatch_get_context:
        if (!o) return 134;
        if (nr == BX_dispatch_set_context) o->context = b;
        else *out = o->context;
        break;
    default: return source_call(p, nr, o, out);
    }
    return -1;
}
