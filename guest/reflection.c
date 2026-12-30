// Read the Objective-C 2 ABI emitted into Mach-O class/protocol sections.
#include "objc_private.h"

struct ivar {
    int32_t *offset;
    const char *name, *type;
    uint32_t alignment, size;
};
struct property { const char *name, *attributes; };
struct ivar_list { uint32_t stride, count; unsigned char data[]; };
struct property_list { uint32_t stride, count; unsigned char data[]; };
typedef const struct ivar *Ivar;
typedef const struct property *Property;

// The non-fragile ABI lets a library add private ivars without recompiling
// clients. Clang emits writable 32-bit offsets in __objc_ivar. The class_ro
// and ivar descriptors may be in __DATA_CONST, so only update the offset cells
// and direct the class at its own copy of the adjusted size information.
void bx_reconcile_ivars(Class c, unsigned depth) {
    if (!c || !c->super || class_isMetaClass(c)) return;
    if (depth >= 256) abort();
    bx_reconcile_ivars(c->super, depth+1);
    const struct class_ro *old = ro(c);
    unsigned parent = ro(c->super)->size;
    if (old->start >= parent) return;
    const struct ivar_list *list = old->ivars;
    unsigned alignment = sizeof(void *);
    if (list) {
        if (list->stride < sizeof(struct ivar) || list->stride > 4096 || list->count > 65536) abort();
        for (unsigned i=0; i<list->count; ++i) {
            Ivar iv = (Ivar)(list->data + (size_t)i*list->stride);
            if (iv->alignment == UINT32_MAX) continue;
            if (iv->alignment > 16) abort();
            unsigned a = 1u << iv->alignment;
            if (a > alignment) alignment = a;
        }
    }
    uint64_t delta = ((uint64_t)parent-old->start + alignment-1) & -(uint64_t)alignment;
    if (old->size < old->start || old->size + delta > INT32_MAX) abort();
    struct class_ro *copy = malloc(sizeof *copy);
    if (!copy) abort();
    *copy = *old;
    copy->start += delta;
    copy->size += delta;
    if (list) for (unsigned i=0; i<list->count; ++i) {
        Ivar iv = (Ivar)(list->data + (size_t)i*list->stride);
        if (iv->offset) {
            if (*iv->offset < 0 || (uint32_t)*iv->offset > old->size) abort();
            *iv->offset += (int32_t)delta;
        }
    }
    c->ro = (const struct class_ro *)((uintptr_t)copy | ((uintptr_t)c->ro & 7));
}

static void **entries(const unsigned char *base, unsigned stride, unsigned count, unsigned minimum, unsigned *n) {
    if (n) *n = 0;
    if (!count || stride < minimum || stride > 4096 || count > 65536) return NULL;
    void **items = calloc(count + 1, sizeof(void *));
    if (!items) return NULL;
    for (unsigned i = 0; i < count; ++i) items[i] = (void *)(base + (size_t)i * stride);
    if (n) *n = count;
    return items;
}
Ivar *class_copyIvarList(Class c, unsigned *n) {
    const struct ivar_list *list = c ? ro(c)->ivars : NULL;
    if (!list) { if (n) *n = 0; return NULL; }
    return (Ivar *)entries(list->data, list->stride, list->count, sizeof(struct ivar), n);
}
Property *class_copyPropertyList(Class c, unsigned *n) {
    const struct property_list *list = c ? ro(c)->properties : NULL;
    if (!list) { if (n) *n = 0; return NULL; }
    return (Property *)entries(list->data, list->stride, list->count, sizeof(struct property), n);
}
Ivar class_getInstanceVariable(Class c, const char *name) {
    for (; c && name; c = c->super) {
        const struct ivar_list *l = ro(c)->ivars;
        if (!l || l->stride < sizeof(struct ivar) || l->stride > 4096 || l->count > 65536) continue;
        for (unsigned i = 0; i < l->count; ++i) {
            Ivar v = (Ivar)(l->data + (size_t)i * l->stride);
            if (v->name && !strcmp(name, v->name)) return v;
        }
    }
    return NULL;
}
Ivar class_getClassVariable(Class c, const char *name) {
    return class_getInstanceVariable(c ? c->isa : NULL, name);
}
const char *ivar_getName(Ivar v) { return v ? v->name : NULL; }
const char *ivar_getTypeEncoding(Ivar v) { return v ? v->type : NULL; }
ptrdiff_t ivar_getOffset(Ivar v) { return v && v->offset ? *v->offset : 0; }
void *object_getIvar(const void *obj, Ivar v) {
    if (!obj || !v || v->size != sizeof(void *) || bx_tagged(obj)) return NULL;
    return *(void *const *)((const uint8_t *)obj + ivar_getOffset(v));
}
void object_setIvar(void *obj, Ivar v, void *value) {
    if (!obj || !v || v->size != sizeof(void *) || bx_tagged(obj)) return;
    *(void **)((uint8_t *)obj + ivar_getOffset(v)) = value;
}
Property class_getProperty(Class c, const char *name) {
    for (; c && name; c = c->super) {
        const struct property_list *l = ro(c)->properties;
        if (!l || l->stride < sizeof(struct property) || l->stride > 4096 || l->count > 65536) continue;
        for (unsigned i = 0; i < l->count; ++i) {
            Property v = (Property)(l->data + (size_t)i * l->stride);
            if (v->name && !strcmp(name, v->name)) return v;
        }
    }
    return NULL;
}
const char *property_getName(Property p) { return p ? p->name : NULL; }
const char *property_getAttributes(Property p) { return p ? p->attributes : NULL; }

typedef struct protocol *Protocol;
struct protocol_list { uintptr_t count; Protocol items[]; };
struct protocol {
    Class isa;
    const char *name;
    const struct protocol_list *adopted;
    const struct method_list *methods[4];
    const struct property_list *properties;
};
struct description { Sel name; const char *type; };
struct adoption { struct adoption *next; Class cls; Protocol proto; };
static struct adoption *registry;
static atomic_bool busy;
bool protocol_isEqual(Protocol a, Protocol b) {
    return a == b || (a && b && !strcmp(a->name, b->name));
}
static bool adopt(Class c, Protocol proto) {
    if (!proto || !proto->name) return false;
    lock(&busy);
    for (struct adoption *a = registry; a; a = a->next)
        if (a->cls == c && protocol_isEqual(a->proto, proto)) { unlock(&busy); return false; }
    struct adoption *a = malloc(sizeof *a);
    if (!a) abort();
    *a = (struct adoption){registry, c, proto};
    registry = a;
    unlock(&busy);
    return true;
}
void bx_register_protocol(Protocol proto) {
    if (!adopt(NULL, proto)) return;
    const struct protocol_list *list = proto->adopted;
    if (list && list->count <= 65536)
        for (size_t i = 0; i < list->count; ++i) adopt(NULL, list->items[i]);
}
void bx_add_protocols(Class c, const struct protocol_list *list) {
    if (!list || list->count > 65536) return;
    for (size_t i = 0; i < list->count; ++i) {
        bx_register_protocol(list->items[i]);
        adopt(c, list->items[i]);
    }
}
bool class_addProtocol(Class c, Protocol p) { return c && adopt(c, p); }
Protocol objc_getProtocol(const char *name) {
    if (!name) return NULL;
    lock(&busy);
    Protocol result = NULL;
    for (struct adoption *a = registry; a; a = a->next)
        if (!a->cls && !strcmp(name, a->proto->name)) { result = a->proto; break; }
    unlock(&busy);
    return result;
}
const char *protocol_getName(Protocol proto) { return proto ? proto->name : NULL; }
static bool conforms(Protocol a, Protocol b, unsigned depth, unsigned *budget) {
    if (!a || !b || depth >= 64 || !*budget) return false;
    --*budget;
    if (protocol_isEqual(a, b)) return true;
    const struct protocol_list *list = a->adopted;
    if (list && list->count <= 65536)
        for (size_t i = 0; i < list->count; ++i)
            if (conforms(list->items[i], b, depth + 1, budget)) return true;
    return false;
}
bool protocol_conformsToProtocol(Protocol a, Protocol b) {
    unsigned budget = 65536;
    return conforms(a, b, 0, &budget);
}
bool class_conformsToProtocol(Class c, Protocol proto) {
    bool found = false;
    lock(&busy);
    for (struct adoption *a = registry; a; a = a->next)
        if (c && a->cls == c && protocol_conformsToProtocol(a->proto, proto)) { found = true; break; }
    unlock(&busy);
    return found;
}
static Protocol *copy_protocols(Class c, unsigned *count) {
    lock(&busy);
    unsigned n = 0;
    for (struct adoption *a = registry; a; a = a->next) if (a->cls == c) ++n;
    Protocol *items = n ? calloc(n + 1, sizeof *items) : NULL;
    unsigned i = 0;
    if (items) for (struct adoption *a = registry; a; a = a->next) if (a->cls == c) items[i++] = a->proto;
    unlock(&busy);
    if (count) *count = i;
    return items;
}
Protocol *objc_copyProtocolList(unsigned *count) { return copy_protocols(NULL, count); }
Protocol *class_copyProtocolList(Class c, unsigned *count) {
    if (!c) { if (count) *count = 0; return NULL; }
    return copy_protocols(c, count);
}
Protocol *protocol_copyProtocolList(Protocol proto, unsigned *count) {
    if (count) *count = 0;
    const struct protocol_list *list = proto ? proto->adopted : NULL;
    if (!list || !list->count || list->count > 65536) return NULL;
    Protocol *items = calloc(list->count + 1, sizeof *items);
    if (!items) return NULL;
    memcpy(items, list->items, list->count * sizeof *items);
    if (count) *count = list->count;
    return items;
}
struct description protocol_getMethodDescription(Protocol p, Sel selector, bool required, bool instance) {
    const struct method_list *list = p ? p->methods[2 * !required + !instance] : NULL;
    struct method_entry e;
    for (unsigned i = 0; bx_method_at(list, i, &e); ++i)
        if (sel_isEqual(selector, e.name)) return (struct description){sel_registerName(e.name), e.type};
    return (struct description){0};
}
struct description *protocol_copyMethodDescriptionList(Protocol p, bool required, bool instance, unsigned *count) {
    if (count) *count = 0;
    const struct method_list *list = p ? p->methods[2 * !required + !instance] : NULL;
    struct method_entry e;
    if (!bx_method_at(list, 0, &e)) return NULL;
    struct description *items = calloc(list->count + 1, sizeof *items);
    if (!items) return NULL;
    for (unsigned i = 0; bx_method_at(list, i, &e); ++i)
        items[i] = (struct description){sel_registerName(e.name), e.type};
    if (count) *count = list->count;
    return items;
}
