#ifndef BX_OBJC_PRIVATE_H
#define BX_OBJC_PRIVATE_H
#include "cf.h"
typedef struct class *Class;
typedef void (*Imp)(void);
typedef const char *Sel;
typedef struct method {
    struct method *next;
    Sel sel;
    char *encoding;
    _Atomic(Imp) imp;
} *Method;
struct method_list { uint32_t stride_flags, count; unsigned char bytes[]; };
struct class_ro {
    uint32_t flags, start, size, pad;
    const void *layout;
    const char *name;
    const struct method_list *methods;
    const struct protocol_list *protocols;
    const struct ivar_list *ivars;
    const void *weak_layout;
    const struct property_list *properties;
};
struct class {
    Class isa, super;
    void *cache, *vtable;
    const struct class_ro *ro;
};
static inline const struct class_ro *ro(Class c) {
    return (const struct class_ro *)((uintptr_t)c->ro & ~(uintptr_t)7);
}

struct method_entry { Sel name; const char *type; Imp imp; };
bool bx_method_at(const struct method_list *, unsigned, struct method_entry *);
struct protocol;
void bx_reconcile_ivars(Class, unsigned);
void bx_register_protocol(struct protocol *);
void bx_add_protocols(Class, const struct protocol_list *);
struct allocation { atomic_uint count; unsigned pad[3]; };
Class object_getClass(const void *);
bool class_isMetaClass(Class);
const char *class_getName(Class);
Class objc_getClass(const char *);
Method class_getInstanceMethod(Class, Sel);
Imp method_getImplementation(Method);
Imp class_getMethodImplementation(Class, Sel);
Sel sel_registerName(const char *);
bool sel_isEqual(Sel, Sel);
void *objc_autorelease(void *);
void *objc_autoreleaseReturnValue(void *);
void __bx_weak_clear(void *);
bool bx_weak_acquire(void *);
void *bx_copy(void *);
void *_Block_copy(const void *);
void _Block_release(const void *);
enum ownership { RETAIN, RELEASE, AUTORELEASE };
Imp bx_ownership_imp(void *, enum ownership);
bool bx_immortal(void *);
void *objc_retain(void *);
void objc_release(void *);

// Darwin ARM64 keeps a pointer to its array of thread-specific slots here.
static inline uintptr_t *bx_tls(void) {
    uintptr_t *slots;
    __asm__("mrs %0, tpidrro_el0" : "=r"(slots));
    return slots;
}
#endif
