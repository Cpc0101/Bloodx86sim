// Objective-C weak storage and compiler-synthesized property accessors.
#include "objc_private.h"

struct weak {
    struct weak *next;
    void *object;
    void **slot;
};
static struct weak *weak_refs[256];
static atomic_bool weak_lock;

static struct weak **bucket(void *object) {
    return &weak_refs[((uintptr_t)object >> 4) & 255];
}
static void unregister_slot(void **slot) {
    if (!*slot) return;
    struct weak **link = bucket(*slot);
    while (*link && (*link)->slot != slot) link = &(*link)->next;
    if (*link) {
        struct weak *old = *link;
        *link = old->next;
        free(old);
    }
    *slot = NULL;
}
static void register_slot(void **slot, void *object) {
    if (object && !bx_immortal(object)) {
        struct weak **head = bucket(object);
        struct weak *entry = malloc(sizeof *entry);
        if (!entry) abort();
        *entry = (struct weak){*head, object, slot};
        *head = entry;
    }
    *slot = object;
}
void __bx_weak_clear(void *obj) {
    lock(&weak_lock);
    struct weak **link = bucket(obj);
    while (*link) {
        struct weak *w = *link;
        if (w->object != obj) { link = &w->next; continue; }
        *link = w->next;
        *w->slot = NULL;
        free(w);
    }
    unlock(&weak_lock);
}
void *objc_storeWeak(void **slot, void *obj) {
    lock(&weak_lock);
    if (*slot != obj) {
        unregister_slot(slot);
        register_slot(slot, obj);
    }
    unlock(&weak_lock);
    return obj;
}
void *objc_initWeak(void **slot, void *obj) {
    *slot = NULL;
    return objc_storeWeak(slot, obj);
}
void *objc_initWeakOrNil(void **slot, void *obj) { return objc_initWeak(slot, obj); }
void *objc_storeWeakOrNil(void **slot, void *obj) { return objc_storeWeak(slot, obj); }
void objc_destroyWeak(void **slot) { objc_storeWeak(slot, NULL); }
void *objc_loadWeakRetained(void **slot) {
    lock(&weak_lock);
    void *obj = *slot;
    if (obj && !bx_weak_acquire(obj)) obj = NULL;
    unlock(&weak_lock);
    return obj;
}
void *objc_loadWeak(void **slot) { return objc_autorelease(objc_loadWeakRetained(slot)); }
void objc_copyWeak(void **dst, void **src) {
    if (dst == src) return;
    lock(&weak_lock);
    register_slot(dst, *src);
    unlock(&weak_lock);
}
void objc_moveWeak(void **dst, void **src) {
    if (dst == src) return;
    lock(&weak_lock);
    register_slot(dst, *src);
    unregister_slot(src);
    unlock(&weak_lock);
}

// Keep the monitor local to the property, independent from a client's
// @synchronized(self). Copy and final release may invoke arbitrary methods.
extern int objc_sync_enter(void *), objc_sync_exit(void *);
static void *monitor(void **slot) { return (void *)((uintptr_t)slot | 1); }

void *objc_getProperty(void *obj, Sel sel, ptrdiff_t offset, bool atomic) {
    (void)sel;
    if (!obj) return NULL;
    if (!offset) return object_getClass(obj);
    void **slot = (void **)((char *)obj + offset);
    if (!atomic) return *slot;
    objc_sync_enter(monitor(slot));
    void *value = objc_retain(*slot);
    objc_sync_exit(monitor(slot));
    return objc_autoreleaseReturnValue(value);
}
void objc_setProperty(void *obj, Sel sel, ptrdiff_t offset, void *value, bool atomic, signed char copy) {
    (void)sel;
    if (!obj || !offset) return;
    void **slot = (void **)((char *)obj + offset);
    value = copy ? bx_copy(value) : objc_retain(value);
    if (atomic) objc_sync_enter(monitor(slot));
    void *old = *slot;
    *slot = value;
    if (atomic) objc_sync_exit(monitor(slot));
    objc_release(old);
}
void objc_setProperty_atomic(void *obj, Sel sel, void *value, ptrdiff_t offset) {
    objc_setProperty(obj, sel, offset, value, true, 0);
}
void objc_setProperty_nonatomic(void *obj, Sel sel, void *value, ptrdiff_t offset) {
    objc_setProperty(obj, sel, offset, value, false, 0);
}
void objc_setProperty_atomic_copy(void *obj, Sel sel, void *value, ptrdiff_t offset) {
    objc_setProperty(obj, sel, offset, value, true, 1);
}
void objc_setProperty_nonatomic_copy(void *obj, Sel sel, void *value, ptrdiff_t offset) {
    objc_setProperty(obj, sel, offset, value, false, 1);
}
