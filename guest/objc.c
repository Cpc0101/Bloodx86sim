// Guest-side Objective-C 2 runtime. The five words of an image class have
// the compiler's layout. Keep mutable state separately so read-only class
// metadata and method lists never have to be patched.
#include "objc_private.h"
struct state {
    struct state *next;
    Class cls;
    Method methods;
    bool registered, initialized;
    uintptr_t *initializing;
    uint64_t epoch;
    Method ownership[3];
};
struct cache { Class cls; Sel sel; Method method; };
static struct state *states[128];
static uint64_t epoch = 1;
static Class root, block_class, literals[8];
static unsigned literal_count;
extern void *_NSConcreteStackBlock[], *_NSConcreteGlobalBlock[], *_NSConcreteMallocBlock[];
extern void __bx_block_refs(void *(*)(void *), void (*)(void *), void (*)(void *));
static bool block_isa(const void *c) {
    return c == _NSConcreteStackBlock || c == _NSConcreteGlobalBlock || c == _NSConcreteMallocBlock;
}
static bool literal(Class c) {
    for (unsigned i = 0; i < literal_count; ++i) if (c == literals[i]) return true;
    return false;
}
void __bx_literal_class(Class c) {
    if (c && !literal(c) && literal_count < 8) literals[literal_count++] = c;
}
static const char *const names[] = {"retain", "release", "autorelease"};
static struct cache cache[512];
static Class bridges[256];
static atomic_bool guard;
struct selector { struct selector *next; char name[]; };
struct association { void *obj; const void *key; void *value; bool owned; struct association *next; };
static struct selector *selectors;
static struct association *associations;
void *_objc_empty_cache[2], *_objc_empty_vtable[1];
static const void *constant_isa;
static Type (*type_of)(Ref);
static Ref (*retain_cf)(Ref);
static void (*release_cf)(Ref);
static Index (*count_cf)(Ref);
void __bx_cf_callbacks(const void *constant, Type (*type)(Ref), Ref (*retain)(Ref), void (*release)(Ref), Index (*count)(Ref)) {
    constant_isa = constant;
    type_of = type;
    retain_cf = retain;
    release_cf = release;
    count_cf = count;
}
extern int printf(const char *, ...);
extern void _dyld_register_func_for_add_image(void (*)(const void *, long));

static struct state *state(Class c, bool create) {
    if (!c) return NULL;
    struct state **slot = &states[((uintptr_t)c >> 4) & 127];
    while (*slot && (*slot)->cls != c) slot = &(*slot)->next;
    if (create && !*slot) {
        *slot = calloc(1, sizeof **slot);
        if (!*slot) abort();
        (*slot)->cls = c;
    }
    return *slot;
}

static bool is_cf(const void *obj) {
    if (bx_tagged(obj)) return true;
    const void *isa = *(const void *const *)obj;
    return type_of && (!isa || isa == constant_isa);
}
void __bx_bridge_class(Type t, Class c) { if (t < 256) bridges[t] = c; }
Class object_getClass(const void *obj) {
    if (!obj) return NULL;
    if (!is_cf(obj)) {
        Class c = *(Class const *)obj;
        return block_isa(c) ? block_class : c;
    }
    Type t = type_of(obj);
    return t < 256 ? bridges[t] : NULL;
}
Class class_getSuperclass(Class c) { return c ? c->super : NULL; }
const char *class_getName(Class c) { return c ? ro(c)->name : ""; }
bool class_isMetaClass(Class c) { return c && (ro(c)->flags & 1); }
size_t class_getInstanceSize(Class c) { return c ? (ro(c)->size + 7ul) & ~7ul : 0; }
const char *object_getClassName(const void *obj) { return class_getName(object_getClass(obj)); }

static Class named(const char *name) {
    for (unsigned i = 0; i < 128; ++i)
        for (struct state *s = states[i]; s; s = s->next)
            if (s->registered && !class_isMetaClass(s->cls) && !strcmp(class_getName(s->cls), name))
                return s->cls;
    return NULL;
}
Sel sel_registerName(const char *name) {
    if (!name) return NULL;
    lock(&guard);
    struct selector *s = selectors;
    while (s && strcmp(name, s->name)) s = s->next;
    if (!s) {
        size_t n = strlen(name) + 1;
        s = malloc(sizeof *s + n);
        if (s) {
            memcpy(s->name, name, n);
            s->next = selectors;
            selectors = s;
        }
    }
    unlock(&guard);
    return s ? s->name : NULL;
}
const char *sel_getName(Sel s) { return s ? s : "<null selector>"; }
bool sel_isEqual(Sel a, Sel b) { return a == b || (a && b && !strcmp(a, b)); }
Class objc_getClass(const char *name) {
    if (!name) return NULL;
    lock(&guard);
    Class c = named(name);
    unlock(&guard);
    return c;
}
Class objc_lookUpClass(const char *name) { return objc_getClass(name); }
Class objc_getMetaClass(const char *name) { return object_getClass(objc_getClass(name)); }

Class objc_allocateClassPair(Class parent, const char *name, size_t bytes) {
    if (!name || !*name || objc_getClass(name) || bytes > SIZE_MAX - sizeof(struct class)) return NULL;
    Class c = calloc(1, sizeof *c + bytes), meta = calloc(1, sizeof *meta + bytes);
    struct class_ro *data = calloc(2, sizeof *data);
    char *copy = strdup(name);
    if (!c || !meta || !data || !copy) {
        free(c); free(meta); free(data); free(copy);
        return NULL;
    }
    data[0].name = data[1].name = copy;
    data[0].size = parent ? class_getInstanceSize(parent) : sizeof(Class);
    data[1].flags = 1;
    data[1].size = sizeof *meta;
    c->super = parent;
    c->isa = meta;
    c->ro = data;
    meta->ro = data + 1;
    meta->super = parent ? parent->isa : c;
    meta->isa = parent ? parent->isa->isa : meta;
    return c;
}
void objc_registerClassPair(Class c) {
    if (!c || class_isMetaClass(c)) return;
    lock(&guard);
    if (!named(class_getName(c))) {
        if (!strcmp(class_getName(c), "NSObject")) root = c;
        if (!strcmp(class_getName(c), "NSBlock")) block_class = c;
        state(c, true)->registered = true;
        state(c->isa, true)->registered = true;
    }
    unlock(&guard);
}

static Method own_method(Class c, Sel s) {
    struct state *info = state(c, false);
    for (Method m = info ? info->methods : NULL; m; m = m->next)
        if (sel_isEqual(m->sel, s)) return m;
    return NULL;
}
Method class_getInstanceMethod(Class c, Sel s) {
    lock(&guard);
    struct cache *bucket = cache + ((((uintptr_t)c >> 3) * 31 ^ (uintptr_t)s) & 511);
    Method m = NULL;
    if (bucket->cls == c && bucket->sel == s) m = bucket->method;
    else {
        for (Class k = c; k && !m; k = k->super) m = own_method(k, s);
        if (m) *bucket = (struct cache){c, s, m};
    }
    unlock(&guard);
    return m;
}
Method class_getClassMethod(Class c, Sel s) { return class_getInstanceMethod(object_getClass(c), s); }
bool class_respondsToSelector(Class c, Sel s) { return class_getInstanceMethod(c, s) != NULL; }
static bool install(Class c, Sel sel, Imp fn, const char *encoding, bool replace) {
    if (!c || !sel || !fn || !encoding) return false;
    sel = sel_registerName(sel);
    if (!sel) return false;
    lock(&guard);
    Method m = NULL;
    if (replace || !own_method(c, sel)) {
        m = calloc(1, sizeof *m);
        if (m && !(m->encoding = strdup(encoding))) { free(m); m = NULL; }
        if (m) {
            struct state *info = state(c, true);
            m->sel = sel;
            atomic_init(&m->imp, fn);
            m->next = info->methods;
            info->methods = m;
            ++epoch;
            memset(cache, 0, sizeof cache);
        }
    }
    unlock(&guard);
    return m != NULL;
}
bool class_addMethod(Class c, Sel s, Imp fn, const char *encoding) { return install(c, s, fn, encoding, false); }
Sel method_getName(Method m) { return m ? m->sel : NULL; }
const char *method_getTypeEncoding(Method m) { return m ? m->encoding : NULL; }
Imp method_getImplementation(Method m) { return m ? atomic_load(&m->imp) : NULL; }
Imp method_setImplementation(Method m, Imp fn) { return m && fn ? atomic_exchange(&m->imp, fn) : NULL; }
Imp class_getMethodImplementation(Class c, Sel s) {
    return method_getImplementation(class_getInstanceMethod(c, s));
}
static Imp require_method(Class c, Sel s) {
    Imp fn = class_getMethodImplementation(c, s);
    if (!fn) {
        printf("unrecognized selector %s sent to %s\n", sel_getName(s), class_getName(c));
        abort();
    }
    return fn;
}
extern void __bx_initialize(Class, Sel, void (*)(Class, Sel));
void __bx_initialized(Class c) {
    lock(&guard);
    struct state *s = state(c, true);
    s->initializing = NULL;
    s->initialized = true;
    unlock(&guard);
}

// The caller owns guard. Drop it before running any user code. +initialize
// can message its own class, wait for a superclass, or unwind an exception.
static void initialize_locked(Class c, struct state *s) {
    if (!s || s->initialized || s->initializing == bx_tls()) return;
    if (c->super) initialize_locked(c->super, state(c->super, false));
    while (s->initializing && s->initializing != bx_tls()) {
        unlock(&guard);
        sched_yield();
        lock(&guard);
    }
    if (s->initialized || s->initializing) return;
    Method m = NULL;
    for (Class k = c->isa; k && !m; k = k->super) m = own_method(k, "initialize");
    if (!m) { s->initialized = true; return; }
    s->initializing = bx_tls();
    unlock(&guard);
    __bx_initialize(c, "initialize", (void (*)(Class, Sel))method_getImplementation(m));
    lock(&guard);
}
static void initialize(Class c) {
    lock(&guard);
    if (c) initialize_locked(c, state(c, false));
    unlock(&guard);
}

__attribute__((visibility("hidden"))) Imp bx_find_method(const void *obj, Sel s) {
    Class c = object_getClass(obj);
    initialize(class_isMetaClass(c) ? (Class)obj : c);
    return require_method(c, s);
}
struct super_info { void *obj; Class cls; };
__attribute__((visibility("hidden"))) Imp bx_find_super(const struct super_info *sup, Sel s, bool skip) {
    return require_method(skip ? sup->cls->super : sup->cls, s);
}

// Absolute method lists use three pointers. Newer toolchains store three
// offsets relative to each field, with an indirect selector reference.
bool bx_method_at(const struct method_list *list, unsigned i, struct method_entry *entry) {
    if (!list || i >= list->count) return false;
    unsigned stride = list->stride_flags & 0xfffc;
    bool small = (list->stride_flags >> 31) != 0;
    if (stride < (small ? 12u : 24u) || list->count > 65536) return false;
    const unsigned char *row = list->bytes + (size_t)i * stride;
    if (small) {
        const int32_t *offset = (const int32_t *)row;
        const char *first = (const char *)row + offset[0];
        entry->name = list->stride_flags & 0x40000000 ? first : *(Sel const *)first;
        entry->type = (const char *)row + 4 + offset[1];
        entry->imp = offset[2] ? (Imp)(row + 8 + offset[2]) : NULL;
    } else memcpy(entry, row, sizeof *entry);
    return true;
}
static void methods(Class cls, const struct method_list *list, bool category) {
    struct method_entry entry;
    for (unsigned i = 0; bx_method_at(list, i, &entry); ++i)
        install(cls, entry.name, entry.imp, entry.type, category);
}
static void add_image(const void *header, long slide) {
    const uint32_t *words = header;
    if (words[0] != 0xfeedfacf) return;
    const uint8_t *cmd = (const uint8_t *)header + 32, *end = cmd + words[5];
    for (unsigned i = 0; i < words[4] && end - cmd >= 8; ++i) {
        const uint32_t *lc = (const uint32_t *)cmd;
        if (lc[1] < 8 || lc[1] > (size_t)(end - cmd)) return;
        if (lc[0] == 0x19 && lc[1] >= 72 && lc[16] <= (lc[1] - 72) / 80) {
            for (unsigned j = 0; j < lc[16]; ++j) {
                const char *sect = (const char *)cmd + 72 + j * 80;
                bool category = !strncmp(sect, "__objc_catlist", 16);
                bool protocols = !strncmp(sect, "__objc_protolist", 16);
                if (!category && !protocols && strncmp(sect, "__objc_classlist", 16)) continue;
                const uint64_t *range = (const uint64_t *)(sect + 32);
                void *const *items = (void *const *)(range[0] + slide);
                if (range[1] > 65536 * 8) abort();
                for (size_t k = 0; k < range[1] / 8; ++k) {
                    if (protocols) bx_register_protocol(items[k]);
                    else if (category) {
                        const struct category {
                            const char *name;
                            Class cls;
                            const struct method_list *instance, *meta;
                            const struct protocol_list *protocols;
                        } *cat = items[k];
                        if (!cat || !cat->cls) continue;
                        methods(cat->cls, cat->instance, true);
                        methods(cat->cls->isa, cat->meta, true);
                        bx_add_protocols(cat->cls, cat->protocols);
                    } else {
                        Class c = items[k];
                        if (!c) continue;
                        // A client's class list can precede its superclass's
                        // image callback. Reconcile the entire chain first.
                        bx_reconcile_ivars(c, 0);
                        methods(c, ro(c)->methods, false);
                        methods(c->isa, ro(c->isa)->methods, false);
                        objc_registerClassPair(c);
                        bx_add_protocols(c, ro(c)->protocols);
                    }
                }
            }
        }
        cmd += lc[1];
    }
}

__attribute__((constructor)) static void register_images(void) {
    _dyld_register_func_for_add_image(add_image);
    __bx_block_refs(objc_retain, objc_release, __bx_weak_clear);
}

// A private prefix leaves all compiler-assigned ivar offsets unchanged.
void *class_createInstance(Class c, size_t tail) {
    if (!c || class_isMetaClass(c)) return NULL;
    lock(&guard);
    struct state *s = state(c, false);
    bool ready = s && s->registered;
    unlock(&guard);
    size_t size = class_getInstanceSize(c);
    if (size < sizeof c) size = sizeof c;
    if (!ready || tail > SIZE_MAX - size - sizeof(struct allocation)) return NULL;
    struct allocation *a = calloc(1, sizeof *a + size + tail);
    if (!a) return NULL;
    atomic_init(&a->count, 1);
    *(Class *)(a + 1) = c;
    return a + 1;
}
void *objc_alloc(Class c) {
    if (!c) return NULL;
    initialize(c);
    Imp alloc = class_getMethodImplementation(c->isa, "alloc");
    return alloc ? ((void *(*)(Class, Sel))alloc)(c, "alloc") : class_createInstance(c, 0);
}
void *objc_allocWithZone(Class c) { return objc_alloc(c); }
void *objc_alloc_init(Class c) {
    void *obj = objc_alloc(c);
    return obj ? ((void *(*)(void *, Sel))bx_find_method(obj, "init"))(obj, "init") : NULL;
}
void objc_removeAssociatedObjects(void *);
void *object_dispose(void *obj) {
    if (obj) {
        __bx_weak_clear(obj);
        // ARC emits a separate destructor for each class's strong and weak
        // ivars. The superclass's destructor must run after the subclass's.
        for (Class c = object_getClass(obj); c; c = c->super) {
            lock(&guard);
            Imp fn = method_getImplementation(own_method(c, ".cxx_destruct"));
            unlock(&guard);
            if (fn) ((void (*)(void *, Sel))fn)(obj, ".cxx_destruct");
        }
        objc_removeAssociatedObjects(obj);
        free((struct allocation *)obj - 1);
    }
    return NULL;
}
// Re-evaluate inherited ownership methods after installing a category or
// adding methods dynamically. Keep the Method, so swizzles remain visible.
__attribute__((visibility("hidden"))) Imp bx_ownership_imp(void *obj, enum ownership op) {
    if (!obj || is_cf(obj)) return NULL;
    Class c = *(Class *)obj;
    lock(&guard);
    struct state *s = state(c, false);
    Imp fn = NULL;
    if (s && s->registered && !class_isMetaClass(c)) {
        initialize_locked(c, s);
        if (s->epoch != epoch) {
            for (int i = 0; i < 3; ++i) {
                Method m = NULL;
                for (Class k = c; k && !m; k = k->super)
                    if (k != root) m = own_method(k, names[i]);
                s->ownership[i] = m;
            }
            s->epoch = epoch;
        }
        fn = method_getImplementation(s->ownership[op]);
    }
    unlock(&guard);
    return fn;
}
__attribute__((visibility("hidden"))) bool bx_immortal(void *obj) {
    if (!obj || bx_tagged(obj)) return true;
    if (is_cf(obj)) return count_cf(obj) == __LONG_MAX__;
    Class c = *(Class *)obj;
    if (block_isa(c)) return (void *)c != _NSConcreteMallocBlock;
    return literal(c) || class_isMetaClass(c);
}
uintptr_t _objc_rootRetainCount(void *obj) {
    if (!obj) return 0;
    if (bx_immortal(obj)) return UINTPTR_MAX;
    if (is_cf(obj)) return count_cf(obj);
    if (block_isa(*(Class *)obj)) return (((unsigned *)obj)[2] & 0xfffe) >> 1;
    return atomic_load(&((struct allocation *)obj)[-1].count);
}
void *_objc_rootRetain(void *obj) {
    if (!obj || bx_tagged(obj)) return obj;
    if (is_cf(obj)) retain_cf(obj);
    else if (block_isa(*(Class *)obj)) {
        if ((void *)*(Class *)obj == _NSConcreteMallocBlock) return _Block_copy(obj);
    } else if (!bx_immortal(obj))
        atomic_fetch_add(&((struct allocation *)obj)[-1].count, 1);
    return obj;
}
void _objc_rootRelease(void *obj) {
    if (!obj || bx_tagged(obj)) return;
    if (is_cf(obj)) { release_cf(obj); return; }
    if (block_isa(*(Class *)obj)) { _Block_release(obj); return; }
    if (bx_immortal(obj) ||
        atomic_fetch_sub(&((struct allocation *)obj)[-1].count, 1) != 1) return;
    __bx_weak_clear(obj);
    Imp dealloc = class_getMethodImplementation(object_getClass(obj), "dealloc");
    if (dealloc) ((void (*)(void *, Sel))dealloc)(obj, "dealloc");
    else object_dispose(obj);
}
// Called with the weak table locked. A final release clears that table
// before freeing the object, so a zero count cannot be resurrected.
bool bx_weak_acquire(void *obj) {
    if (bx_immortal(obj)) return true;
    if (block_isa(*(Class *)obj)) {
        atomic_uint *flags = (atomic_uint *)((char *)obj + 8);
        unsigned f = atomic_load(flags);
        while (f & 0xfffe) {
            if ((f & 0xfffe) == 0xfffe || atomic_compare_exchange_weak(flags, &f, f + 2)) return true;
        }
        return false;
    }
    atomic_uint *count = is_cf(obj) ? &((struct base *)obj)->count : &((struct allocation *)obj)[-1].count;
    unsigned n = atomic_load(count);
    while (n && !atomic_compare_exchange_weak(count, &n, n + 1)) {}
    return n != 0;
}
void *objc_retainBlock(void *obj) { return _Block_copy(obj); }
void *bx_copy(void *obj) {
    if (!obj || bx_tagged(obj)) return obj;
    if (block_isa(*(Class *)obj)) return _Block_copy(obj);
    Imp copy = bx_find_method(obj, "copy");
    return ((void *(*)(void *, Sel))copy)(obj, "copy");
}
void *objc_retain(void *obj) {
    Imp fn = bx_ownership_imp(obj, RETAIN);
    return fn ? ((void *(*)(void *, Sel))fn)(obj, names[RETAIN]) : _objc_rootRetain(obj);
}
void objc_release(void *obj) {
    Imp fn = bx_ownership_imp(obj, RELEASE);
    if (fn) ((void (*)(void *, Sel))fn)(obj, names[RELEASE]);
    else _objc_rootRelease(obj);
}
void objc_storeStrong(void **slot, void *obj) {
    void *old = *slot;
    if (old == obj) return;
    *slot = objc_retain(obj);
    objc_release(old);
}
void objc_enumerationMutation(void *obj) { (void)obj; abort(); }
void *objc_getAssociatedObject(void *obj, const void *key) {
    void *result = NULL;
    lock(&guard);
    for (struct association *a = associations; a; a = a->next)
        if (a->obj == obj && a->key == key) { result = a->value; break; }
    unlock(&guard);
    return result;
}
void objc_setAssociatedObject(void *obj, const void *key, void *value, uintptr_t policy) {
    if (!obj || !key) return;
    void *held = NULL;
    bool own = (policy & 1) != 0;
    if (value && own) value = (policy & 2) ? bx_copy(value) : objc_retain(value);
    lock(&guard);
    struct association **slot = &associations;
    while (*slot && ((*slot)->obj != obj || (*slot)->key != key)) slot = &(*slot)->next;
    struct association *a = *slot;
    if (a && a->owned) held = a->value;
    if (!value) {
        if (a) { *slot = a->next; free(a); }
    } else {
        if (!a) *slot = a = calloc(1, sizeof *a);
        if (!a) abort();
        a->obj = obj; a->key = key; a->value = value; a->owned = own;
    }
    unlock(&guard);
    if (held) objc_release(held);
}
void objc_removeAssociatedObjects(void *obj) {
    if (!obj) return;
    struct association *removed = NULL;
    lock(&guard);
    struct association **slot = &associations;
    while (*slot) {
        struct association *a = *slot;
        if (a->obj != obj) { slot = &a->next; continue; }
        *slot = a->next;
        a->next = removed;
        removed = a;
    }
    unlock(&guard);
    while (removed) {
        struct association *a = removed;
        removed = a->next;
        if (a->owned) objc_release(a->value);
        free(a);
    }
}

Class *objc_copyClassList(unsigned *count) {
    unsigned n = 0;
    lock(&guard);
    for (unsigned i = 0; i < 128; ++i)
        for (struct state *s = states[i]; s; s = s->next)
            if (s->registered && !class_isMetaClass(s->cls)) ++n;
    Class *list = calloc(n + 1, sizeof *list);
    unsigned j = 0;
    if (list) {
        for (unsigned i = 0; i < 128; ++i)
            for (struct state *s = states[i]; s; s = s->next)
                if (s->registered && !class_isMetaClass(s->cls)) list[j++] = s->cls;
    }
    unlock(&guard);
    if (count) *count = j;
    return list;
}
int objc_getClassList(Class *buffer, int capacity) {
    unsigned n;
    Class *list = objc_copyClassList(&n);
    if (buffer && capacity > 0) memcpy(buffer, list, sizeof(Class) * (n < (unsigned)capacity ? n : (unsigned)capacity));
    free(list);
    return (int)n;
}
Method *class_copyMethodList(Class c, unsigned *count) {
    lock(&guard);
    struct state *s = state(c, false);
    unsigned n = 0;
    for (Method m = s ? s->methods : NULL; m; m = m->next) ++n;
    Method *list = n ? calloc(n + 1, sizeof *list) : NULL;
    if (list) {
        unsigned i = 0;
        for (Method m = s->methods; m; m = m->next) list[i++] = m;
    }
    unlock(&guard);
    if (count) *count = list ? n : 0;
    return list;
}
Imp class_replaceMethod(Class c, Sel name, Imp imp, const char *encoding) {
    if (!c || !name || !imp) return NULL;
    lock(&guard);
    Method m = own_method(c, name);
    unlock(&guard);
    if (m) return method_setImplementation(m, imp);
    class_addMethod(c, name, imp, encoding);
    return NULL;
}
void method_exchangeImplementations(Method a, Method b) {
    if (!a || !b || a == b) return;
    lock(&guard);
    Imp prev = atomic_exchange(&a->imp, atomic_load(&b->imp));
    atomic_store(&b->imp, prev);
    unlock(&guard);
}
