#define _GNU_SOURCE
#include "storage.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// File I/O against the task's memory objects completes at submission.
// Darwin's completed requests remain addressable by aiocb until a single
// aio_return. There is no host aiocb or direct guest callback pointer.
enum { LIMIT = 256, NOP = 0, RD = 1, WR = 2, SYNC = 3 };
struct completion {
    uint64_t address, result;
    unsigned fd, error;
};
struct bx_aio {
    struct completion item[LIMIT];
    unsigned used;
};
struct notify { uint32_t kind, signal; };
struct request {
    uint64_t address, args[4];
    unsigned op;
    struct notify event;
};

static struct completion *lookup(struct bx_aio *s, uint64_t addr) {
    for (unsigned i = 0; i < s->used; ++i)
        if (s->item[i].address == addr) return s->item + i;
    return NULL;
}

static int valid_event(struct notify event) {
    if (!event.kind) return 0;
    return event.kind == 1 && event.signal && event.signal <= 31 &&
           event.signal != 9 && event.signal != 17 ? 0 : 22;
}

static int decode(struct bx_process *p, uint64_t addr, struct request *r, int op) {
    if (!addr || !bx_access(p, addr, 80, BX_R)) return 14;
    if (lookup(p->task->fs->aio, addr)) return 22;
    const uint8_t *raw = p->ram + addr;
    uint32_t fd;
    memcpy(&fd, raw, 4);
    r->address = addr;
    r->args[0] = fd;
    memcpy(&r->args[3], raw + 8, 8);
    memcpy(&r->args[1], raw + 16, 16);
    memcpy(&r->event, raw + 40, sizeof r->event);
    if (op < 0) {
        memcpy(&r->op, raw + 72, 4);
        if (r->op > WR) return 22;
    } else r->op = op;
    if (valid_event(r->event)) return 22;
    if (r->op == NOP) return 0;
    int err = bx_file_check(p, fd, r->op != RD);
    if (err || r->op == SYNC) return err;
    uint64_t dst = bx_strip(r->args[1]), n = r->args[2];
    if (n > INT32_MAX || r->args[3] > INT64_MAX || (!dst && n)) return 22;
    return bx_access(p, dst, n, r->op == RD ? BX_W : BX_R) ? 0 : 14;
}

static int submit(struct bx_process *p, const uint64_t *list, unsigned count, int op,
                  struct notify event) {
    struct bx_aio *s = p->task->fs->aio;
    if (valid_event(event)) return 22;
    struct request *batch = calloc(count, sizeof *batch);
    if (!batch) return 12;
    int rc = 0;
    unsigned used = 0;
    // Validate the entire vector, including duplicate aiocb addresses,
    // before changing any file, completion queue or guest buffer.
    for (unsigned i = 0; i < count; ++i) {
        uint64_t addr = bx_strip(list[i]);
        if (!addr && op < 0) continue;
        for (unsigned j = 0; j < used; ++j)
            if (batch[j].address == addr) { rc = 22; goto done; }
        if ((rc = decode(p, addr, batch + used, op))) goto done;
        ++used;
    }
    if (used > LIMIT - s->used) { rc = 35; goto done; }
    for (unsigned i = 0; i < used; ++i) {
        struct request *r = batch + i;
        struct completion *c = s->item + s->used++;
        *c = (struct completion){.address = r->address, .fd = r->args[0]};
        if (r->op) {
            int nr = r->op == RD ? 153 : r->op == WR ? 154 : 95;
            c->error = bx_files(p, nr, r->args, &c->result);
        }
        if (op >= 0 && r->event.kind) bx_signal_queue(p, r->event.signal);
    }
    if (event.kind) bx_signal_queue(p, event.signal);
    pthread_cond_broadcast(&p->task->change);
done:
    free(batch);
    return rc;
}

static int suspend(struct bx_process *p, uint64_t *list, unsigned count, uint64_t timeout) {
    struct bx_aio *s = p->task->fs->aio;
    struct timespec until;
    if (timeout) {
        struct timespec interval;
        if (!bx_access(p, timeout, sizeof interval, BX_R)) return 14;
        memcpy(&interval, p->ram + timeout, sizeof interval);
        clock_gettime(CLOCK_REALTIME, &until);
        if ((unsigned long)interval.tv_nsec >= 1000000000 || interval.tv_sec < 0 ||
            interval.tv_sec >= INT64_MAX - until.tv_sec) return 22;
        until.tv_sec += interval.tv_sec;
        until.tv_nsec += interval.tv_nsec;
        if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
    }
    for (;;) {
        if (!s->used) return 22;
        for (unsigned i = 0; i < count; ++i)
            if (lookup(s, bx_strip(list[i]))) return 0;
        if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
        int rc = bx_wait(p, timeout ? &until : NULL);
        if (rc) return rc == ETIMEDOUT ? 35 : 22;
    }
}

int bx_aio_trap(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    struct bx_storage *fs = p->task->fs;
    if (!fs->aio) fs->aio = calloc(1, sizeof *fs->aio);
    struct bx_aio *s = fs->aio;
    if (!s) return 12;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]);
    switch (nr) {
    case 314: case 317: {
        struct completion *c = lookup(s, a);
        if (!c) return 22;
        if (nr == 317) { *out = c->error; return 0; }
        int err = c->error;
        *out = c->result;
        *c = s->item[--s->used];
        pthread_cond_broadcast(&p->task->change);
        return err;
    }
    case 316: {
        struct completion *c = lookup(s, b);
        if (b && !c) return 22;
        if (c && c->fd != (unsigned)a) return 9;
        if (!c && a >= BX_FDS) return 9;
        if (!c && !fs->files[a]) return 9;
        *out = 1; // AIO_ALLDONE
        return 0;
    }
    case 313:
        if (a != 0x80 && a != 0x400000) return 22;
        return submit(p, &b, 1, SYNC, (struct notify){0});
    case 318: case 319:
        return submit(p, &a, 1, nr == 318 ? RD : WR, (struct notify){0});
    case 315: case 320: case 421: {
        bool lio = nr == 320;
        unsigned count = lio ? x[2] : x[1];
        uint64_t list[LIMIT], addr = lio ? b : a;
        if (!count || count > LIMIT || (lio && a != 1 && a != 2)) return 22;
        if (!bx_access(p, addr, count * 8, BX_R)) return 14;
        memcpy(list, p->ram + addr, count * 8);
        if (!lio) return suspend(p, list, count, bx_strip(x[2]));
        struct notify event = {0};
        if (a == 1 && x[3]) {
            if (!bx_access(p, bx_strip(x[3]), sizeof event, BX_R)) return 14;
            memcpy(&event, p->ram + bx_strip(x[3]), sizeof event);
        }
        return submit(p, list, count, -1, event);
    }
    default: return 78;
    }
}

int bx_aio_call(struct bx_process *p, enum call nr, uint64_t *out) {
    int err = bx_aio_trap(p, 313 + nr - BX_aio_fsync, p->cpu.x, out);
    return err ? bx_errno(p, out, err) : -1;
}
