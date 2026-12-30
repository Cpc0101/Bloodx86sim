#define _GNU_SOURCE
#include "events.h"
#include "storage.h"
#include <stdlib.h>
#include <string.h>

enum { MAX_EVENTS = 1024, ADD = 1, DEL = 2, ENABLE = 4, DISABLE = 8, ONE = 16,
       CLEAR = 32, RECEIPT = 64, DISPATCH = 128, SPECIFIC = 256, VANISHED = 512, ERROR = 0x4000, EOF_FLAG = 0x8000,
       READ = -1, WRITE = -2, PROC = -5, TIMER = -7, MACHPORT = -8, USER = -10 };
struct event {
    uint64_t id;
    int16_t filter;
    uint16_t flags;
    uint32_t notes;
    int64_t data;
    uint64_t cookie, ext[2];
};
struct watch {
    struct event e;
    struct bx_message *held;
    uint64_t next, interval;
    bool armed, pending, previous, vanished;
};
struct bx_kqueue {
    struct watch *list;
    unsigned used, count, refs;
    bool closed;
};
struct descriptor { int32_t fd; uint16_t events, result; };
_Static_assert(sizeof(struct event) == 48 && sizeof(struct descriptor) == 8, "Darwin event ABI");

static void drop(struct bx_kqueue *q) {
    if (--q->refs) return;
    free(q->list);
    free(q);
}

// Closing a descriptor removes its read/write registrations. A new
// description with the same number must never inherit old user data.
void bx_kqueue_forget(struct bx_kqueue *q, unsigned fd) {
    for (unsigned i = q->used; i; --i) {
        struct event *e = &q->list[i-1].e;
        if (e->id != fd || (e->filter != READ && e->filter != WRITE)) continue;
        // EV_VANISHED with EV_DISPATCH2 keeps a detached registration
        // until delivery or explicit deletion. Never watch the reused fd.
        if ((e->flags & (DISPATCH | SPECIFIC | VANISHED)) == (DISPATCH | SPECIFIC | VANISHED))
            q->list[i-1].vanished = true;
        else q->list[i-1] = q->list[--q->used];
    }
}

void bx_kqueue_exit(struct bx_kqueue *q, uint32_t pid, int status) {
    for (unsigned i = 0; i < q->used; ++i) {
        struct watch *w = q->list + i;
        if (w->e.filter != PROC || w->e.id != pid || w->pending) continue;
        w->e.data = status;
        w->pending = true;
    }
}

void bx_kqueue_close(struct bx_task *t, struct bx_kqueue *q) {
    for (unsigned i = 0; i < q->used; ++i) bx_drop_event(t, q->list[i].held);
    q->closed = true;
    pthread_cond_broadcast(&t->change);
    drop(q);
}

static int duration(struct bx_process *p, uint64_t addr, bool micros, uint64_t *end) {
    if (!addr) { *end = UINT64_MAX; return 0; }
    int64_t ts[2];
    if (!bx_access(p, addr, sizeof ts, BX_R)) return 14;
    memcpy(ts, p->ram + addr, sizeof ts);
    if (micros) ts[1] = (int32_t)ts[1] * INT64_C(1000);
    if ((uint64_t)ts[0] > UINT64_MAX / BX_NS - 1 || (uint64_t)ts[1] >= BX_NS) return 22;
    *end = bx_after_ns((uint64_t)ts[0] * BX_NS + ts[1]);
    return 0;
}

static uint64_t periodic(uint64_t end, bool stdio) {
    uint64_t soon = bx_after_ns(20000000);
    return stdio && soon < end ? soon : end;
}

static bool interrupted(struct bx_process *p) {
    return p->task->stopping || (p->pending & ~p->sigmask);
}

static int poll_call(struct bx_process *p, const uint64_t *x, uint64_t *out) {
    uint64_t ptr = bx_strip(x[0]), count = x[1];
    int ms = x[2];
    uint64_t end = ms < 0 ? UINT64_MAX : bx_after_ns((uint64_t)ms * 1000000);
    if (count > MAX_EVENTS) return 22;
    struct descriptor list[MAX_EVENTS];
    size_t n = count * sizeof *list;
    if (n && !bx_access(p, ptr, n, BX_R | BX_W)) return 14;
    if (n) memcpy(list, p->ram + ptr, n);
    bool stdio = false;
    for (;;) {
        *out = 0;
        for (unsigned i = 0; i < count; ++i) {
            struct descriptor *d = list + i;
            uint64_t bytes;
            d->result = d->fd < 0 ? 0 : bx_file_poll(p, d->fd, d->events, &bytes);
            if (bx_file_periodic(p, d->fd)) stdio = true;
            if (d->result) ++*out;
        }
        if (*out || bx_deadline_elapsed(end)) break;
        if (interrupted(p)) return 4;
        bx_event_wait(p, periodic(end, stdio));
    }
    if (n && !bx_access(p, ptr, n, BX_W)) return 14;
    if (n) memcpy(p->ram + ptr, list, n);
    return 0;
}

static int select_call(struct bx_process *p, const uint64_t *x, bool precise, uint64_t *out) {
    if (x[0] > MAX_EVENTS) return 22;
    unsigned count = x[0];
    size_t n = ((count + 31) / 32) * 4;
    uint32_t in[3][MAX_EVENTS / 32] = {{0}}, ready[3][MAX_EVENTS / 32];
    uint64_t ptr[3] = {bx_strip(x[1]), bx_strip(x[2]), bx_strip(x[3])};
    for (unsigned i = 0; i < 3; ++i) if (ptr[i] && n) {
        if (!bx_access(p, ptr[i], n, BX_R | BX_W)) return 14;
        memcpy(in[i], p->ram + ptr[i], n);
    }
    uint64_t end;
    int err = duration(p, bx_strip(x[4]), !precise, &end);
    if (err) return err;
    uint32_t mask = p->sigmask;
    if (precise && x[5]) {
        if (!bx_access(p, bx_strip(x[5]), 4, BX_R)) return 14;
        memcpy(&p->sigmask, p->ram + bx_strip(x[5]), 4);
        p->sigmask &= ~((1u<<8) | (1u<<16));
    }
    bool stdio = false;
    for (;;) {
        *out = 0;
        memset(ready, 0, sizeof ready);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t bit = 1u << (i % 32), k = i / 32;
            int events = (in[0][k] & bit ? 1 : 0) | (in[1][k] & bit ? 4 : 0) | (in[2][k] & bit ? 2 : 0);
            if (!events) continue;
            uint64_t bytes;
            int re = bx_file_poll(p, i, events, &bytes);
            if (re & 32) { err = 9; break; }
            if (bx_file_periodic(p, i)) stdio = true;
            if ((events & 1) && (re & 25)) { ready[0][k] |= bit; ++*out; }
            if ((events & 4) && (re & 12)) { ready[1][k] |= bit; ++*out; }
            if ((events & 2) && (re & 2)) { ready[2][k] |= bit; ++*out; }
        }
        if (err || *out || bx_deadline_elapsed(end)) break;
        if (interrupted(p)) { err = 4; break; }
        bx_event_wait(p, periodic(end, stdio));
    }
    if (err == 4 && precise && x[5] && !p->task->stopping) {
        p->saved_mask = mask;
        p->restore_mask = true;
    } else p->sigmask = mask;
    if (err) return err;
    for (unsigned i = 0; i < 3; ++i) if (ptr[i] && n) {
        if (!bx_access(p, ptr[i], n, BX_W)) return 14;
        memcpy(p->ram + ptr[i], ready[i], n);
    }
    return 0;
}

static int configure_timer(struct watch *w) {
    unsigned f = w->e.notes;
    uint64_t unit = f & 1 ? BX_NS : f & 2 ? 1000 : f & 0x104 ? 1 : 1000000;
    if (w->e.data < 0 || (uint64_t)w->e.data > UINT64_MAX / unit ||
        __builtin_popcount(f & 0x107) > 1) return 22;
    uint64_t delta = unit * w->e.data;
    if (f & 8) {
        w->e.flags |= ONE;
        w->next = bx_when(delta, !(f & 0x100) ? CLOCK_REALTIME : f & 0x80 ? CLOCK_BOOTTIME : CLOCK_MONOTONIC);
    } else {
        w->interval = delta ? delta : 1;
        w->next = bx_after_ns(delta);
    }
    return 0;
}

static bool dispatch2(const struct event *e) {
    return e->filter == MACHPORT && (e->flags & (DISPATCH | SPECIFIC)) == (DISPATCH | SPECIFIC);
}

static int apply(struct bx_task *t, struct bx_kqueue *q, struct event e) {
    unsigned i;
    for (i = 0; i < q->used; ++i) {
        struct event *old = &q->list[i].e;
        if (old->id == e.id && old->filter == e.filter &&
            !((old->flags ^ e.flags) & SPECIFIC) &&
            (!(e.flags & SPECIFIC) || old->cookie == e.cookie)) break;
    }
    if (i < q->used && q->list[i].held) return 36; // EINPROGRESS
    if (e.flags & DEL) {
        if (i == q->used) return 2;
        struct watch *w = q->list + i;
        if (w->armed && dispatch2(&w->e) && (w->e.notes & 2) && !w->e.ext[1]) {
            w->held = bx_take_event(t, w->e.id);
            if (w->held) return 36;
        }
        q->list[i] = q->list[--q->used];
        return 0;
    }
    if (e.flags & ADD) {
        struct watch w = {.e = e, .armed = true};
        if (e.filter == TIMER) {
            int err = configure_timer(&w);
            if (err) return err;
        } else if (e.filter == PROC) {
            if (!(e.notes & 0x80000000u) || (e.notes & ~0x84000000u)) return 22;
            int status = 0;
            int rc = bx_child_status(t, e.id, &status);
            if (rc < 0) return 3;
            w.pending = rc != 0;
            w.e.data = status;
        } else if (e.filter != READ && e.filter != WRITE && e.filter != MACHPORT && e.filter != USER)
            return 22;
        if (i == q->count) {
            if (i == MAX_EVENTS) return 28;
            unsigned count = q->count ? q->count * 2 : 8;
            void *list = reallocarray(q->list, count, sizeof *q->list);
            if (!list) return 12;
            q->list = list;
            q->count = count;
        }
        if (i == q->used) ++q->used;
        q->list[i] = w;
    } else if (i == q->used) return 2;
    struct watch *w = q->list + i;
    if (e.flags & ENABLE) { w->armed = true; w->previous = false; }
    if (e.flags & DISABLE) w->armed = false;
    if (e.filter == USER) {
        unsigned value = e.notes & 0xffffff;
        if (e.notes & 0x01000000) w->pending = true;
        if ((e.notes >> 30) == 1) w->e.notes &= value;
        if ((e.notes >> 30) == 2) w->e.notes |= value;
        if ((e.notes >> 30) == 3) w->e.notes = value;
    }
    return 0;
}

static bool fire(struct bx_process *p, struct watch *w, struct event *e, uint64_t *end,
                 unsigned *message_bytes) {
    *e = w->e;
    if (!w->armed) return false;
    if (w->vanished) {
        e->flags |= VANISHED | ONE;
        e->data = 0;
    } else if (e->filter == PROC) {
        int status = w->e.data;
        if (!w->pending) {
            int rc = bx_child_status(p->task, e->id, &status);
            if (rc < 0) { e->flags |= ERROR | ONE; e->data = 3; return true; }
            if (!rc) return false;
        }
        e->flags |= EOF_FLAG | ONE;
        e->data = e->notes & 0x04000000u ? status : 0;
    } else if (e->filter == TIMER) {
        uint64_t now = bx_clock_ns(CLOCK_MONOTONIC);
        if (now < w->next) {
            if (w->next < *end) *end = w->next;
            return false;
        }
        e->data = w->interval ? 1 + (now - w->next) / w->interval : 1;
        if (w->interval) w->next += e->data * w->interval;
    } else if (e->filter == MACHPORT) {
        if (w->held && !message_bytes) return false;
        int rc = bx_port_event(p, e->id, &e->notes, e->ext, w->held,
                               dispatch2(e) ? message_bytes : NULL);
        if (!rc) return false;
        if (w->held) { w->held = NULL; e->flags |= DEL; }
        if (rc < 0) { e->flags |= ERROR | ONE; e->data = 2; }
    } else if (e->filter == USER) {
        if (!w->pending) return false;
        e->notes &= 0xffffff;
        if (e->flags & CLEAR) w->pending = false;
    } else {
        e->flags &= ~VANISHED;
        uint64_t amount;
        int re = bx_file_poll(p, e->id, e->filter == READ ? 1 : 4, &amount);
        if (bx_file_periodic(p, e->id)) *end = periodic(*end, true);
        if (!re) { w->previous = false; return false; }
        if ((e->flags & CLEAR) && w->previous) return false;
        w->previous = true;
        e->data = amount;
        if (re & 24) e->flags |= EOF_FLAG;
        if (re & 32) { e->flags |= ERROR | ONE; e->data = 9; }
    }
    if (e->flags & DISPATCH) w->armed = false;
    return true;
}

static int process(struct bx_process *p, struct bx_kqueue *q, const uint64_t *x,
                   bool wide, uint64_t *out) {
    if (x[2] > MAX_EVENTS || x[4] > MAX_EVENTS) return 22;
    uint64_t changes = bx_strip(x[1]), result = bx_strip(x[3]), deadline;
    unsigned width = wide ? 48 : 32, n = x[2], capacity = x[4], sent = 0;
    if (!bx_access(p, changes, n * width, BX_R) || !bx_access(p, result, capacity * width, BX_W)) return 14;
    int rc = duration(p, bx_strip(x[wide ? 6 : 5]), false, &deadline);
    if (rc) return rc;
    if (wide && (x[5] & 1)) deadline = 0;
    struct event *input = n ? calloc(n, sizeof *input) : NULL;
    if (n && !input) return 12;
    for (unsigned i = 0; i < n; ++i)
        memcpy(input + i, p->ram + changes + i * width, width);
    for (unsigned i = 0; i < n; ++i) {
        struct event e = input[i];
        int err = apply(p->task, q, e);
        if (!err && !(e.flags & RECEIPT)) continue;
        if (sent >= capacity) { free(input); return err ? err : 22; }
        e.flags = ERROR;
        e.data = err;
        memcpy(p->ram + result + sent++ * width, &e, width);
    }
    free(input);
    if (n) pthread_cond_broadcast(&p->task->change);
    while (!sent && capacity) {
        if (q->closed) return 9;
        if (!bx_access(p, result, capacity * width, BX_W)) return 14;
        uint64_t end = deadline;
        unsigned message_bytes = 0;
        for (unsigned i = q->used; i && sent < capacity; --i) {
            struct event e;
            if (!fire(p, q->list + i - 1, &e, &end, wide ? &message_bytes : NULL)) continue;
            if (e.flags & (ONE | DEL)) q->list[i-1] = q->list[--q->used];
            memcpy(p->ram + result + sent++ * width, &e, width);
        }
        if (sent || bx_deadline_elapsed(deadline)) break;
        if (interrupted(p)) return 4;
        bx_event_wait(p, end);
    }
    *out = sent;
    return 0;
}

int bx_event_trap(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    if (nr == 230 || nr == 417) return poll_call(p, x, out);
    if (nr == 93 || nr == 407 || nr == 394 || nr == 395) return select_call(p, x, nr == 394 || nr == 395, out);
    if (nr == 362) {
        struct bx_kqueue *q = calloc(1, sizeof *q);
        if (!q) return 12;
        q->refs = 1;
        int rc = bx_kqueue_open(p, q, out);
        if (rc) free(q);
        return rc;
    }
    struct bx_kqueue *q = bx_kqueue_get(p, x[0]);
    if (!q) return 9;
    ++q->refs;
    int rc = process(p, q, x, nr == 369, out);
    drop(q);
    return rc;
}

int bx_event_call(struct bx_process *p, enum call nr, uint64_t *out) {
    static const int ops[] = {362, 363, 369, 230, 93, 394};
    if (nr == BX___darwin_check_fd_set_overflow) {
        *out = p->cpu.x[0] < MAX_EVENTS;
        return -1;
    }
    int err = bx_event_trap(p, ops[nr - BX_kqueue], p->cpu.x, out);
    return err ? bx_errno(p, out, err) : -1;
}
