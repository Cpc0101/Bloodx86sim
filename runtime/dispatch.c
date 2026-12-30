#define _GNU_SOURCE
#include "events.h"
#include "storage.h"
#include <stdlib.h>
#include <string.h>

// Dispatch handles name task-private metadata. A scheduled function always
// enters through a normal guest thread and the ARM64 execution loop.
enum { SEM = 1, GROUP, SERIAL, TIMER, FD_READ, FD_WRITE, PROC_EXIT, PORT_DEATH, PORT_RECEIVE, LIMIT = 256, HANDLE_OFFSET = 4096 };
struct handler {
    uint64_t block, dispose;
    unsigned refs;
};
struct object {
    struct handler *handler, *cancel;
    uint64_t on_cancel;
    uint64_t descriptor, data;
    uint64_t count, context, callback, start, interval, issued, turn;
    unsigned kind, refs, waits, suspended;
    bool cancelled, active, reaped, main_timer, delivering;
};
struct main_job {
    struct main_job *next;
    struct object *group;
    const struct object *watch;
    uint64_t fn, arg, when, generation;
    unsigned refs;
    bool notify, waiting, done;
};
struct bx_events {
    struct object slot[LIMIT], main;
    struct main_job *head, *tail;
    unsigned queued, timers, cursor;
    bool prefer_job;
};
static struct bx_events *events(struct bx_task *t) {
    if (!t->events) {
        t->events = calloc(1, sizeof *t->events);
        if (t->events) t->events->main = (struct object){.kind = SERIAL, .refs = 1};
    }
    return t->events;
}

static bool source(const struct object *o) { return o && o->kind >= TIMER; }

void bx_dispatch_end(struct bx_task *t) {
    if (!t->events) return;
    for (unsigned i = 0; i < LIMIT; ++i) {
        free(t->events->slot[i].handler);
        free(t->events->slot[i].cancel);
    }
    while (t->events->head) {
        struct main_job *job = t->events->head;
        t->events->head = job->next;
        free(job);
    }
    free(t->events);
    t->events = NULL;
}

void bx_dispatch_forget(struct bx_task *t, unsigned fd) {
    if (!t->events) return;
    for (unsigned i = 0; i < LIMIT; ++i) {
        struct object *o = t->events->slot + i;
        if (o->refs && (o->kind == FD_READ || o->kind == FD_WRITE) && o->descriptor == fd) o->cancelled = true;
    }
    pthread_cond_broadcast(&t->change);
}

// waitpid may consume a status before a suspended dispatch worker runs.
void bx_dispatch_reaped(struct bx_task *t, uint32_t pid) {
    if (!t->events) return;
    for (unsigned i = 0; i < LIMIT; ++i) {
        struct object *o = t->events->slot + i;
        if (o->refs && o->kind == PROC_EXIT && o->descriptor == pid) o->reaped = true;
    }
    pthread_cond_broadcast(&t->change);
}

static uint64_t system_data(struct bx_process *p) { return p->gateway + BX_DARWIN_PAGE; }

static struct object *get(struct bx_process *p, uint64_t id) {
    if (id == system_data(p) + BX_MAIN_QUEUE) {
        struct bx_events *e = events(p->task);
        return e ? &e->main : NULL;
    }
    uint64_t offset = id - system_data(p) - HANDLE_OFFSET;
    if (offset % 8 || offset / 8 >= LIMIT || !p->task->events) return NULL;
    struct object *o = p->task->events->slot + offset / 8;
    return o->refs ? o : NULL;
}

static uint64_t make(struct bx_process *p, unsigned kind, uint64_t count) {
    struct bx_task *t = p->task;
    if (!events(t)) return 0;
    for (unsigned i = 0; i < LIMIT; ++i) {
        struct object *o = t->events->slot + i;
        if (o->refs) continue;
        *o = (struct object){.kind = kind, .refs = 1, .count = count,
                             .suspended = kind >= TIMER, .start = UINT64_MAX};
        struct object *q = source(o) ? get(p, count) : NULL;
        if (q) ++q->refs; // the target must outlive a suspended source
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

static void release_object(struct bx_process *p, struct object *o) {
    if (--o->refs || !source(o)) return;
    struct object *q = get(p, o->count);
    if (q) --q->refs;
}

// Main-queue callbacks must run on the original guest thread and use its
// TLS. Deferred and group-notify work never blocks runnable FIFO work.
static int submit_main(struct bx_process *p, uint64_t fn, uint64_t arg, uint64_t when,
                       struct object *group, bool on_empty, const struct object *watch, bool sync) {
    if (sync && !p->slot) return 134;
    if ((fn & 3) || !bx_access(p, fn, 4, BX_X)) return 139;
    struct bx_events *e = events(p->task);
    if (!e || e->queued >= 65536) return 126;
    struct main_job *job = calloc(1, sizeof *job);
    if (!job) return 126;
    *job = (struct main_job){.fn = fn, .arg = arg, .when = when, .watch = watch, .group = group,
                             .notify = on_empty, .refs = sync ? 2u : 1u};
    if (group) {
        ++group->refs;
        if (!on_empty) ++group->count;
        else if (group->count) { job->waiting = true; job->generation = group->turn; }
    }
    if (!e->head) e->head = job;
    else e->tail->next = job;
    e->tail = job;
    ++e->queued;
    notify(p);
    if (sync) {
        while (!job->done && !p->task->stopping) bx_wait(p, NULL);
        if (!--job->refs) free(job);
    }
    return -1;
}

// Main-queue timers share the main thread's wait, including nested run
// loops. One worker per timer exhausts guest thread slots even while idle.
static struct object *next_timer(struct bx_events *e, uint64_t now, uint64_t *until) {
    for (unsigned i = 0; i < LIMIT; ++i) {
        unsigned n = (e->cursor + i) % LIMIT;
        struct object *o = e->slot + n;
        if (!o->main_timer || o->delivering) continue;
        if (!o->cancelled) {
            if (o->suspended || !o->callback) continue;
            if (o->start > now) {
                if (o->start < *until) *until = o->start;
                continue;
            }
        }
        e->cursor = (n + 1) % LIMIT;
        return o;
    }
    return NULL;
}

static int deliver_timer(struct bx_process *, struct object *, uint64_t);

static int drain_main(struct bx_process *p, bool once, uint64_t deadline, uint64_t *out) {
    if (p->slot) return 134;
    struct bx_events *e = events(p->task);
    if (!e) return 126;
    while (!p->task->stopping) {
        if (bx_restart(p, true, out)) return -1;
        uint64_t until = deadline, now = bx_clock_ns(CLOCK_MONOTONIC);
        struct main_job *job = e->head, *prev = NULL;
        for (; job; prev = job, job = job->next) {
            if (job->waiting && job->generation == job->group->turn) continue;
            if (job->when <= now) break;
            if (job->when < until) until = job->when;
        }
        if (e->timers && !(job && e->prefer_job)) {
            struct object *timer = next_timer(e, now, &until);
            if (timer) {
                e->prefer_job = true;
                int rc = deliver_timer(p, timer, now);
                if (rc >= 0) return rc;
                if (once) { *out = 1; return -1; }
                continue;
            }
        }
        e->prefer_job = false;
        if (!job) {
            if (deadline <= now) return -1;
            bx_event_wait(p, until);
            continue;
        }
        if (prev) prev->next = job->next;
        else e->head = job->next;
        if (e->tail == job) e->tail = prev;
        --e->queued;
        uint64_t ignored;
        int rc = -1;
        if (!job->watch || (!job->watch->cancelled && !job->watch->suspended))
            rc = bx_callback(p, job->fn, job->arg, 0, &ignored);
        if (job->group) {
            if (!job->notify && job->group->count && !--job->group->count) ++job->group->turn;
            release_object(p, job->group);
        }
        job->done = true;
        if (!--job->refs) free(job);
        notify(p);
        if (rc >= 0) return rc;
        if (once) { *out = 1; return -1; }
    }
    return p->task->status;
}

static int invoke(struct bx_process *p, struct object *q, uint64_t ticket, uint64_t fn,
                  uint64_t arg, const struct object *watch) {
    if (q && q == &p->task->events->main)
        return submit_main(p, fn, arg, 0, NULL, false, watch, true);
    if (q) {
        if (ticket == UINT64_MAX) ticket = q->issued++;
        while (!p->task->stopping && ticket != q->turn) bx_wait(p, NULL);
    }
    uint64_t ignored;
    int rc = p->task->stopping || (watch && (watch->cancelled || watch->suspended))
             ? -1 : bx_callback(p, fn, arg, 0, &ignored);
    if (q) { ++q->turn; notify(p); }
    return rc;
}

static int drop_handler(struct bx_process *p, struct handler *h) {
    if (!h || --h->refs) return -1;
    uint64_t dispose = h->dispose, arg = h->block, ignored;
    free(h);
    return p->task->stopping ? -1 : bx_callback(p, dispose, arg, 0, &ignored);
}

static int clear_handler(struct bx_process *p, struct object *o) {
    struct handler *h = o->handler, *cancel = o->cancel;
    o->handler = o->cancel = NULL;
    o->callback = o->on_cancel = 0;
    int rc = drop_handler(p, h);
    int end = drop_handler(p, cancel);
    return rc < 0 ? end : rc;
}

static void advance_timer(struct object *o, uint64_t now) {
    o->data = 1;
    if (!o->interval || o->interval == UINT64_MAX) {
        o->start = UINT64_MAX;
        return;
    }
    uint64_t elapsed = now - o->start;
    o->data += elapsed / o->interval;
    // Keep the original phase even when callbacks take multiple intervals.
    uint64_t delta = o->interval - elapsed % o->interval;
    o->start = delta > UINT64_MAX - now ? UINT64_MAX : now + delta;
}

static int retire_timer(struct bx_process *p, struct object *o) {
    o->main_timer = false;
    --p->task->events->timers;
    int rc = clear_handler(p, o);
    o->active = o->delivering = false;
    release_object(p, o);
    return rc;
}

static int deliver_timer(struct bx_process *p, struct object *o, uint64_t now) {
    o->delivering = true;
    bool cancelling = o->cancelled;
    if (!cancelling) advance_timer(o, now);
    struct handler *h = cancelling ? o->cancel : o->handler;
    uint64_t fn = cancelling ? o->on_cancel : o->callback;
    if (h) ++h->refs;
    uint64_t ignored;
    int rc = fn ? bx_callback(p, fn, h ? h->block : o->context, 0, &ignored) : -1;
    int drop = drop_handler(p, h);
    if (rc < 0) rc = drop;
    if (cancelling || (o->cancelled && !o->on_cancel)) {
        drop = retire_timer(p, o);
        if (rc < 0) rc = drop;
    } else o->delivering = false;
    return rc;
}

static int run_source(struct bx_process *p, struct object *o, struct object *q) {
    int rc = -1;
    while (!o->cancelled && !p->task->stopping) {
        if (o->suspended || !o->callback) { bx_wait(p, NULL); continue; }
        if (o->kind == TIMER) {
            if (o->start == UINT64_MAX) { bx_wait(p, NULL); continue; }
            if (!bx_deadline_elapsed(o->start)) { bx_event_wait(p, o->start); continue; }
            advance_timer(o, bx_clock_ns(CLOCK_MONOTONIC));
        } else if (o->kind >= PROC_EXIT) {
            int ready = o->kind == PROC_EXIT ?
                (o->reaped ? 1 : bx_child_status(p->task, o->descriptor, NULL)) :
                bx_port_ready(p->task, o->descriptor, o->kind == PORT_DEATH);
            if (ready < 0) { o->cancelled = true; break; }
            if (!ready) { bx_wait(p, NULL); continue; }
            o->data = o->kind == PROC_EXIT ? UINT32_C(0x80000000) : 1;
        } else {
            int events = bx_file_poll(p, o->descriptor, o->kind == FD_READ ? 1 : 4, &o->data);
            if (events & 32) { o->cancelled = true; break; }
            if (!events) {
                bx_event_wait(p, bx_file_periodic(p, o->descriptor) ? bx_after_ns(5000000) : UINT64_MAX);
                continue;
            }
        }
        // The handler can cancel or replace itself, or another thread can
        // do so while this invocation waits for its serial queue ticket.
        struct handler *h = o->handler;
        if (h) ++h->refs;
        rc = invoke(p, q, UINT64_MAX, o->callback, h ? h->block : o->context, o);
        int drop = drop_handler(p, h);
        if (rc < 0) rc = drop;
        if (o->kind == PROC_EXIT || o->kind == PORT_DEATH) o->cancelled = true;
        if (rc >= 0) break;
    }
    // Deliver cancellation once on the target queue, after the last event
    // callback. Cancellation itself must not suppress this invocation.
    if (o->cancelled && o->on_cancel && !p->task->stopping && rc < 0) {
        struct handler *h = o->cancel;
        if (h) ++h->refs;
        rc = invoke(p, q, UINT64_MAX, o->on_cancel, h ? h->block : o->context, NULL);
        int end = drop_handler(p, h);
        if (rc < 0) rc = end;
    }
    int drop = clear_handler(p, o);
    o->active = false;
    return rc < 0 ? drop : rc;
}

int bx_perform_work(struct bx_process *p) {
    struct bx_work job = p->work;
    struct object *q = get(p, job.queue), *o = get(p, job.owner);
    int rc;
    if (source(o)) rc = run_source(p, o, q);
    else {
        if (o && job.notify) wait_object(p, o, UINT64_MAX);
        while (!p->task->stopping && !bx_deadline_elapsed(job.when)) bx_event_wait(p, job.when);
        rc = invoke(p, q, job.ticket, p->cpu.pc, p->cpu.x[0], NULL);
        if (o && !job.notify && o->count && !--o->count) ++o->turn;
    }
    if (q) --q->refs;
    if (o) release_object(p, o);
    notify(p);
    if (rc < 0) p->thread_exit = true;
    return rc;
}

static int schedule(struct bx_process *p, uint64_t id, uint64_t fn, uint64_t arg,
                    uint64_t when, uint64_t owner, bool on_empty) {
    if (!queue(p, id)) return 134;
    struct object *q = get(p, id), *o = get(p, owner);
    if (!source(o) && id == system_data(p) + BX_MAIN_QUEUE)
        return submit_main(p, fn, arg, when, o, on_empty, NULL, false);
    if (o && o->kind == TIMER && id == system_data(p) + BX_MAIN_QUEUE) {
        o->active = o->main_timer = true;
        ++o->refs;
        ++p->task->events->timers;
        notify(p);
        return -1;
    }
    bool fifo = q && !when && !on_empty && !source(o);
    struct bx_work job = {.queue = id, .owner = owner, .when = when, .notify = on_empty,
                          .ticket = fifo ? q->issued : UINT64_MAX};
    if (bx_spawn(p, 0, 0, fn, arg, &job)) return 126;
    if (fifo) ++q->issued;
    if (q) ++q->refs;
    if (o) {
        ++o->refs;
        if (o->kind == GROUP && !on_empty) ++o->count;
        if (source(o)) o->active = true;
    }
    return -1;
}

static int source_call(struct bx_process *p, enum call nr, struct object *o, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    if (!source(o)) return 134;
    switch (nr) {
    case BX_dispatch_source_get_data: *out = o->data; return -1;
    case BX_dispatch_source_get_handle: *out = o->descriptor; return -1;
    case BX_dispatch_source_set_timer:
        if (o->kind != TIMER) return 134;
        o->start = x[1] ? decode_time(x[1]) : bx_clock_ns(CLOCK_MONOTONIC);
        o->interval = x[2];
        break;
    case BX_dispatch_source_set_event_handler_f: case BX___bx_source_block:
    case BX_dispatch_source_set_cancel_handler_f: case BX___bx_cancel_block: {
        bool cancel = nr == BX_dispatch_source_set_cancel_handler_f || nr == BX___bx_cancel_block;
        uint64_t fn = x[1];
        struct handler *h = NULL;
        if ((nr == BX___bx_source_block || nr == BX___bx_cancel_block) && x[1]) {
            if (!bx_access(p, x[2], 4, BX_X) || !bx_access(p, x[3], 4, BX_X)) return 139;
            h = malloc(sizeof *h);
            if (!h) return 126;
            *h = (struct handler){x[1], x[3], 1};
            fn = x[2];
        } else if (fn && !bx_access(p, fn, 4, BX_X)) return 139;
        struct handler *prev = cancel ? o->cancel : o->handler;
        if (cancel) { o->cancel = h; o->on_cancel = fn; }
        else { o->handler = h; o->callback = fn; }
        int drop = drop_handler(p, prev);
        if (drop >= 0) return drop;
        break;
    }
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
    if (o->main_timer && o->cancelled && !o->delivering && !o->on_cancel)
        return retire_timer(p, o);
    if (!o->active && o->cancelled) return clear_handler(p, o);
    if (!o->active && !o->suspended && !o->cancelled && o->callback)
        return schedule(p, o->count, o->callback, 0, 0, x[0], false);
    return -1;
}

int bx_dispatch_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = x[0], b = x[1];
    struct object *o = get(p, a);
    switch (nr) {
    case BX_dispatch_main: return drain_main(p, false, UINT64_MAX, out);
    case BX___bx_main_poll: return drain_main(p, true, decode_time(a), out);
    case BX_dispatch_get_main_queue: *out = system_data(p) + BX_MAIN_QUEUE; break;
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
        if (!--o->count) ++o->turn;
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
            int rc = invoke(p, o, UINT64_MAX, x[2], b, NULL);
            if (o) --o->refs;
            return rc;
        }
    case BX_dispatch_group_async_f: case BX_dispatch_group_notify_f:
        if (!o || o->kind != GROUP) return 134;
        return schedule(p, b, x[3], x[2], 0, a, nr == BX_dispatch_group_notify_f);
    case BX_dispatch_retain: case BX_dispatch_release:
        if (a == system_data(p) + BX_GLOBAL_QUEUE || a == system_data(p) + BX_MAIN_QUEUE) break;
        if (!o) return 134;
        if (nr == BX_dispatch_retain) {
            if (o->refs >= INT32_MAX) return 134;
            ++o->refs;
        } else {
            release_object(p, o);
            if (source(o) && o->refs == (unsigned)o->active) {
                o->cancelled = true;
                notify(p);
                if (o->main_timer && !o->delivering && !o->on_cancel) return retire_timer(p, o);
                if (!o->active) return clear_handler(p, o);
            }
        }
        break;
    case BX_dispatch_source_create:
        if (!queue(p, x[3])) break;
        if (a == system_data(p) + BX_TIMER_TYPE && !b) *out = make(p, TIMER, x[3]);
        else if (a == system_data(p) + BX_PROC_TYPE && x[2] == UINT32_C(0x80000000) &&
                 bx_child_status(p->task, b, NULL) >= 0) {
            *out = make(p, PROC_EXIT, x[3]);
            if (*out) get(p, *out)->descriptor = b;
        } else if (b && b <= UINT32_MAX &&
                   ((a == system_data(p) + BX_MACH_SEND_TYPE && x[2] == 1) ||
                    (a == system_data(p) + BX_MACH_RECV_TYPE && !x[2]))) {
            bool death = a == system_data(p) + BX_MACH_SEND_TYPE;
            if (bx_port_ready(p->task, b, death) < 0) break;
            *out = make(p, death ? PORT_DEATH : PORT_RECEIVE, x[3]);
            if (*out) get(p, *out)->descriptor = b;
        } else if (b < BX_FDS && !x[2] &&
                 (a == system_data(p) + BX_READ_TYPE || a == system_data(p) + BX_WRITE_TYPE)) {
            uint64_t ignored;
            if (bx_file_poll(p, b, 0, &ignored) & 32) break;
            *out = make(p, a == system_data(p) + BX_READ_TYPE ? FD_READ : FD_WRITE, x[3]);
            if (*out) get(p, *out)->descriptor = b;
        }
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
