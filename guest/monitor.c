// @synchronized is recursive and keyed by the exact receiver. Never hold a
// table lock while waiting for an object (different monitors may be nested).
#include "objc_private.h"
extern void os_unfair_lock_lock(uint32_t *), os_unfair_lock_unlock(uint32_t *);
struct monitor {
    void *obj;
    uintptr_t *owner;
    uint32_t gate;
    unsigned depth, refs;
    struct monitor *next;
};
static struct bucket {
    atomic_bool busy;
    struct monitor first;
} monitors[64];
static struct bucket *bucket(void *obj) {
    uintptr_t x = (uintptr_t)obj;
    return monitors + (((x >> 4) ^ x ^ (x >> 12)) & 63);
}
static struct monitor *lookup(struct bucket *b, void *obj, bool add) {
    struct monitor *spare = NULL;
    for (struct monitor *m = &b->first; m; m = m->next) {
        if (m->obj == obj) return m;
        if (!m->obj) spare = m;
    }
    if (!add) return NULL;
    // Reuse idle entries. A bucket grows only for simultaneously held
    // monitors, which also bounds the number of live host-side mutexes.
    if (!spare) {
        spare = calloc(1, sizeof *spare);
        if (!spare) abort();
        spare->next = b->first.next;
        b->first.next = spare;
    }
    spare->obj = obj;
    return spare;
}
int objc_sync_enter(void *obj) {
    if (!obj) return 0;
    struct bucket *b = bucket(obj);
    lock(&b->busy);
    struct monitor *m = lookup(b, obj, true);
    if (m->owner == bx_tls()) {
        ++m->depth;
    } else {
        ++m->refs;
        unlock(&b->busy);
        os_unfair_lock_lock(&m->gate);
        lock(&b->busy);
        m->owner = bx_tls();
        m->depth = 1;
    }
    unlock(&b->busy);
    return 0;
}
int objc_sync_exit(void *obj) {
    if (!obj) return 0;
    struct bucket *b = bucket(obj);
    lock(&b->busy);
    struct monitor *m = lookup(b, obj, false);
    if (!m || m->owner != bx_tls()) {
        unlock(&b->busy);
        return -1;
    }
    if (!--m->depth) {
        m->owner = NULL;
        if (!--m->refs) m->obj = NULL;
        os_unfair_lock_unlock(&m->gate);
    }
    unlock(&b->busy);
    return 0;
}
