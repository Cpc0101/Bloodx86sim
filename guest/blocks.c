// Clang Blocks ABI, implemented inside the guest. The executable helpers
// in block descriptors always run as ARM64 code, including nested copies.
#include "guest.h"
typedef void (^action)(void);
typedef void (*work)(void *);

extern void dispatch_async_f(void *, void *, work);
extern void dispatch_sync_f(void *, void *, work);
extern void dispatch_after_f(uint64_t, void *, void *, work);
extern void dispatch_group_async_f(void *, void *, void *, work);
extern void dispatch_group_notify_f(void *, void *, void *, work);

void *_NSConcreteGlobalBlock[32], *_NSConcreteStackBlock[32], *_NSConcreteMallocBlock[32];
enum { HEAP = 1 << 24, HELPERS = 1 << 25, GLOBAL = 1 << 28, MASK = 0xfffe };
enum { OBJECT = 3, BLOCK = 7, BYREF = 8, WEAK = 16, BYREF_CALLER = 128 };

static void *(*retain_object)(void *);
static void (*release_object)(void *), (*clear_weak)(void *);
void __bx_block_refs(void *(*retain_fn)(void *), void (*release_fn)(void *), void (*weak_fn)(void *)) {
    retain_object = retain_fn;
    release_object = release_fn;
    clear_weak = weak_fn;
}

struct descriptor {
    uintptr_t reserved, size;
    void (*copy)(void *, const void *);
    void (*dispose)(const void *);
};

struct block {
    void *isa;
    atomic_uint flags;
    unsigned reserved;
    void *invoke;
    const struct descriptor *desc;
};

struct shared {
    void *isa;
    struct shared *forward;
    atomic_uint flags;
    unsigned size;
    void (*copy)(struct shared *, struct shared *);
    void (*dispose)(struct shared *);
};

// Saturated counts are immortal. The ABI reserves the low bit for
// deallocation and uses even increments for strong references.
static void retain(atomic_uint *word) {
    unsigned f = atomic_load(word);
    while ((f & MASK) != MASK && !atomic_compare_exchange_weak(word, &f, f + 2)) {}
}

static bool last(atomic_uint *word) {
    unsigned f = atomic_load(word);
    while ((f & MASK) && (f & MASK) != MASK) {
        if (atomic_compare_exchange_weak(word, &f, f - 2)) return (f & MASK) == 2;
    }
    return false;
}

void *_Block_copy(const void *source) {
    struct block *b = (struct block *)source;
    if (!b) return NULL;
    unsigned f = atomic_load(&b->flags);
    if (f & HEAP) retain(&b->flags);
    if (f & (GLOBAL | HEAP)) return b;
    size_t n = b->desc->size;
    if (n < sizeof *b) return NULL;
    struct block *copy = malloc(n);
    if (!copy) return NULL;
    memcpy(copy, b, n);
    copy->isa = _NSConcreteMallocBlock;
    atomic_store(&copy->flags, (f & ~0xffffu) | HEAP | 2);
    if (f & HELPERS) b->desc->copy(copy, b);
    return copy;
}

void _Block_release(const void *source) {
    struct block *b = (struct block *)source;
    if (!b || !(atomic_load(&b->flags) & HEAP) || !last(&b->flags)) return;
    if (clear_weak) clear_weak(b);
    if (atomic_load(&b->flags) & HELPERS) b->desc->dispose(b);
    free(b);
}

static struct shared *keep_shared(struct shared *s) {
    static atomic_bool busy;
    lock(&busy);
    struct shared *v = s->forward;
    if (atomic_load(&v->flags) & HEAP) {
        retain(&v->flags);
        unlock(&busy);
        return v;
    }
    if (s->size < offsetof(struct shared, copy) ||
        ((atomic_load(&s->flags) & HELPERS) && s->size < sizeof *s)) abort();
    v = malloc(s->size);
    if (!v) abort();
    memcpy(v, s, s->size);
    atomic_store(&v->flags, (atomic_load(&s->flags) & ~0xffffu) | HEAP | 4);
    v->forward = s->forward = v; // both the stack scope and its first copy own it
    unlock(&busy);
    if (atomic_load(&s->flags) & HELPERS) s->copy(v, s);
    return v;
}

void _Block_object_assign(void *dest, const void *src, int flags) {
    void *v = (void *)src;
    if (!(flags & BYREF_CALLER)) {
        if (flags & BYREF) v = keep_shared(v);
        else if ((flags & 7) == BLOCK) v = _Block_copy(v);
        else if ((flags & (WEAK | 7)) == OBJECT && retain_object) v = retain_object(v);
    }
    *(void **)dest = v;
}

void _Block_object_dispose(const void *src, int flags) {
    if (flags & BYREF_CALLER) return;
    if (flags & BYREF) {
        struct shared *s = ((const struct shared *)src)->forward;
        if (!(atomic_load(&s->flags) & HEAP) || !last(&s->flags)) return;
        if (atomic_load(&s->flags) & HELPERS) s->dispose(s);
        free(s);
    } else if ((flags & 7) == BLOCK) _Block_release(src);
    else if ((flags & (WEAK | 7)) == OBJECT && release_object) release_object((void *)src);
}

static void call(void *ctx) { ((action)ctx)(); }
static void run(void *ctx) { call(ctx); _Block_release(ctx); }
static void *copy(action fn) {
    void *owned = _Block_copy(fn);
    if (!owned) abort();
    return owned;
}

void dispatch_once_f(_Atomic(long) *predicate, void *ctx, work fn) {
    long old = 0;
    if (atomic_compare_exchange_strong(predicate, &old, 1)) {
        fn(ctx);
        atomic_store_explicit(predicate, -1, memory_order_release);
    } else {
        while (atomic_load_explicit(predicate, memory_order_acquire) != -1) sched_yield();
    }
}
void dispatch_once(_Atomic(long) *p, action fn) { dispatch_once_f(p, fn, call); }
void dispatch_sync(void *q, action fn) { dispatch_sync_f(q, fn, call); }
void dispatch_async(void *q, action fn) { dispatch_async_f(q, copy(fn), run); }
void dispatch_after(uint64_t t, void *q, action fn) { dispatch_after_f(t, q, copy(fn), run); }
void dispatch_group_async(void *g, void *q, action fn) { dispatch_group_async_f(g, q, copy(fn), run); }
void dispatch_group_notify(void *g, void *q, action fn) { dispatch_group_notify_f(g, q, copy(fn), run); }

// The host scheduler owns one reference to each installed block. It runs
// the destructor as guest code only after the last invocation has returned.
extern void __bx_source_block(void *, void *, work, work);
extern void __bx_cancel_block(void *, void *, work, work);
static void drop(void *ctx) { _Block_release(ctx); }
void dispatch_source_set_event_handler(void *source, action fn) {
    __bx_source_block(source, fn ? copy(fn) : NULL, call, drop);
}
void dispatch_source_set_cancel_handler(void *source, action fn) {
    __bx_cancel_block(source, fn ? copy(fn) : NULL, call, drop);
}
