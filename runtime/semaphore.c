// Darwin named POSIX semaphores. Names have task-local scope. A handle
// inherited by fork keeps a shared counter, never a host sem_t pointer.
#define _GNU_SOURCE
#include "internal.h"
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

enum { NAMES = 128, CREATE = 0x200, EXCLUSIVE = 0x800 };
struct bx_named_sem {
    char name[32];
    unsigned opens, waiters;
    _Atomic unsigned *value;
};

static void release(struct bx_named_sem *s) {
    if (s->value && !s->name[0] && !s->opens && !s->waiters) {
        munmap(s->value, BX_PAGE);
        s->value = NULL;
    }
}

void bx_sems_end(struct bx_task *t) {
    if (!t->named) return;
    for (unsigned i = 0; i < NAMES; ++i)
        if (t->named[i].value) munmap(t->named[i].value, BX_PAGE);
    free(t->named);
}

static int by_name(struct bx_process *p, enum call nr, uint64_t *out, uint64_t base) {
    struct bx_task *t = p->task;
    const uint64_t *x = p->cpu.x;
    const char *name = bx_string(p, x[0], 256);
    if (!name) return 14;
    if (name[0] != '/' || !name[1] || strchr(name + 1, '/')) return 22;
    if (strlen(name) >= sizeof t->named->name) return 63;
    unsigned flags = nr == BX_sem_open ? x[1] : 0;
    if (!t->named && (flags & CREATE)) {
        t->named = calloc(NAMES, sizeof *t->named);
        if (!t->named) return 12;
    }
    if (!t->named) return 2;
    struct bx_named_sem *slot = NULL;
    for (unsigned i = 0; i < NAMES; ++i) {
        struct bx_named_sem *s = t->named + i;
        if (!s->value && !slot) slot = s;
        if (strcmp(s->name, name)) continue;
        if (nr == BX_sem_unlink) {
            s->name[0] = 0;
            release(s);
            return 0;
        }
        if ((flags & CREATE) && (flags & EXCLUSIVE)) return 17;
        if (s->opens == UINT_MAX) return 24;
        ++s->opens;
        *out = base + i * 8;
        return 0;
    }
    if (!(flags & CREATE)) return 2;
    if (!slot) return 28;
    // Apple ARM64 varargs live on the guest stack, after the mode.
    unsigned initial;
    if (!bx_access(p, p->cpu.sp, 16, BX_R)) return 14;
    memcpy(&initial, p->ram + p->cpu.sp + 8, 4);
    if (initial > INT_MAX) return 22;
    void *page = mmap(NULL, BX_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 12;
    slot->value = page;
    atomic_init(slot->value, initial);
    memcpy(slot->name, name, strlen(name) + 1);
    slot->opens = 1;
    *out = base + (slot - t->named) * 8;
    return 0;
}

static int operation(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_task *t = p->task;
    uint64_t base = p->gateway + BX_DARWIN_PAGE + 1024;
    if (nr == BX_sem_open || nr == BX_sem_unlink) return by_name(p, nr, out, base);
    uint64_t offset = bx_strip(p->cpu.x[0]) - base;
    if (!t->named || offset >= NAMES * 8 || (offset & 7)) return 22;
    struct bx_named_sem *s = t->named + offset / 8;
    if (!s->opens) return 22;
    if (nr == BX_sem_close) {
        --s->opens;
        release(s);
        pthread_cond_broadcast(&t->change);
        return 0;
    }
    if (nr == BX_sem_post) {
        unsigned n = atomic_load(s->value);
        do {
            if (n == INT_MAX) return 84;
        } while (!atomic_compare_exchange_weak(s->value, &n, n + 1));
        pthread_cond_broadcast(&t->change);
        return 0;
    }
    int err = 0;
    ++s->waiters;
    for (;;) {
        if (!s->opens) { err = 22; break; }
        unsigned n = atomic_load(s->value);
        if (n) {
            if (atomic_compare_exchange_weak(s->value, &n, n - 1)) break;
            continue;
        }
        if (nr == BX_sem_trywait) { err = 35; break; }
        if (t->stopping || (p->pending & ~p->sigmask)) { err = 4; break; }
        bx_wait(p, NULL);
    }
    --s->waiters;
    release(s);
    return err;
}

int bx_sem_call(struct bx_process *p, enum call nr, uint64_t *out) {
    int err = operation(p, nr, out);
    return err ? bx_errno(p, out, err) : -1;
}
