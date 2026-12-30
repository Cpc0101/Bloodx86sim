// ARM64 ObjC returned-object convention. Keep a single deferred +1 in
// Darwin TSD. Ordinary autorelease messages mark the entry as already sent.
#include "objc_private.h"
enum { PENDING = 0x2c, SITE, POOL, PLUS_ONE = 1, SENT = 2 };
#define DISABLED UINTPTR_MAX
#define CALLER ((uintptr_t)__builtin_return_address(0))
extern int pthread_key_init_np(unsigned long, void (*)(void *));
struct pool {
    struct pool *parent;
    void **items;
    size_t count, capacity;
};
static struct pool *push(uintptr_t *tls) {
    struct pool *p = calloc(1, sizeof *p);
    if (!p) abort();
    p->parent = (struct pool *)tls[POOL];
    tls[POOL] = (uintptr_t)p;
    return p;
}
static void enqueue(uintptr_t *tls, void *obj) {
    if (bx_immortal(obj)) return;
    struct pool *p = (struct pool *)tls[POOL];
    if (!p) p = push(tls);
    if (p->count == p->capacity) {
        if (p->capacity > SIZE_MAX / sizeof(void *) / 2) abort();
        size_t size = p->capacity ? 2 * p->capacity : 16;
        void **list = realloc(p->items, size * sizeof *list);
        if (!list) abort();
        p->items = list;
        p->capacity = size;
    }
    p->items[p->count++] = obj;
}
static void *send(uintptr_t *tls, void *obj, Imp fn) {
    if (fn) return ((void *(*)(void *, Sel))fn)(obj, "autorelease");
    enqueue(tls, obj);
    return obj;
}
static void flush(uintptr_t *tls) {
    uintptr_t pending = tls[PENDING];
    if (!pending || pending == DISABLED) return;
    tls[SITE] = 0;
    // In a user override a nested producer cannot replace our entry. If
    // that override throws, leave the optimization off for this thread.
    tls[PENDING] = DISABLED;
    void *obj = (void *)(pending & ~(uintptr_t)3);
    send(tls, obj, pending & SENT ? NULL : bx_ownership_imp(obj, AUTORELEASE));
    tls[PENDING] = 0;
}
void *objc_autoreleasePoolPush(void) {
    uintptr_t *tls = bx_tls();
    flush(tls);
    return push(tls);
}
static void drain_pending(uintptr_t *tls) {
    uintptr_t pending;
    // The lifetime has ended. Release the reserved +1 directly, without
    // sending -autorelease for a pool entry that will never be created.
    while ((pending = tls[PENDING]) && pending != DISABLED) {
        tls[SITE] = tls[PENDING] = 0;
        objc_release((void *)(pending & ~(uintptr_t)3));
    }
}
void objc_autoreleasePoolPop(void *token) {
    uintptr_t *tls = bx_tls();
    for (;;) {
        drain_pending(tls);
        struct pool *p = (struct pool *)tls[POOL];
        if (!p) return;
        if (p->count) {
            // Releases can recursively push or populate pools.
            objc_release(p->items[--p->count]);
            continue;
        }
        tls[POOL] = (uintptr_t)p->parent;
        bool done = token == p;
        free(p->items);
        free(p);
        if (done) return;
    }
}
static void end_pending(void *value) {
    uintptr_t *tls = bx_tls();
    tls[PENDING] = (uintptr_t)value;
    drain_pending(tls);
}
static void end_pool(void *value) {
    bx_tls()[POOL] = (uintptr_t)value;
    objc_autoreleasePoolPop(NULL);
}
__attribute__((constructor)) static void keys(void) {
    if (pthread_key_init_np(PENDING, end_pending) || pthread_key_init_np(SITE, NULL) ||
        pthread_key_init_np(POOL, end_pool)) abort();
}
static bool marker(uintptr_t site) {
    return site && *(const uint32_t *)site == 0xaa1d03fd; // mov x29, x29
}
static void *defer(void *obj, uintptr_t site, bool sent, Imp fn) {
    uintptr_t *tls = bx_tls();
    flush(tls);
    if (!obj || bx_tagged(obj)) return obj;
    if (tls[PENDING] == DISABLED || (!sent && (fn || bx_immortal(obj)) && !marker(site)))
        return send(tls, obj, fn);
    if (sent && bx_immortal(obj)) return obj;
    tls[SITE] = site;
    tls[PENDING] = (uintptr_t)obj | PLUS_ONE | (sent ? SENT : 0);
    return obj;
}
void *_objc_rootAutorelease(void *obj) { return defer(obj, CALLER, true, NULL); }
void *objc_autorelease(void *obj) {
    if (!obj || bx_tagged(obj)) return obj;
    Imp fn = bx_ownership_imp(obj, AUTORELEASE);
    if (fn) return ((void *(*)(void *, Sel))fn)(obj, "autorelease");
    return defer(obj, CALLER, true, NULL);
}
void *objc_retainAutorelease(void *obj) { return objc_autorelease(objc_retain(obj)); }
void *objc_autoreleaseReturnValue(void *obj) {
    Imp fn = bx_ownership_imp(obj, AUTORELEASE);
    return defer(obj, CALLER, false, fn);
}
void *objc_retainAutoreleaseReturnValue(void *obj) {
    obj = objc_retain(obj);
    return defer(obj, CALLER, false, bx_ownership_imp(obj, AUTORELEASE));
}
static void *accept(void *obj, uintptr_t caller, bool adjacent, bool unsafe) {
    uintptr_t *tls = bx_tls(), site = tls[SITE];
    if (site && (adjacent ? caller - site == 4 : caller - site == 8 || marker(site))) {
        tls[SITE] = tls[PENDING] = 0;
        if (unsafe) objc_release(obj);
        return obj;
    }
    flush(tls);
    return unsafe ? obj : objc_retain(obj);
}
void *objc_retainAutoreleasedReturnValue(void *obj) { return accept(obj, CALLER, false, false); }
void *objc_claimAutoreleasedReturnValue(void *obj) { return accept(obj, CALLER, true, false); }
void *objc_unsafeClaimAutoreleasedReturnValue(void *obj) { return accept(obj, CALLER, false, true); }
