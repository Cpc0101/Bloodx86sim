// Objective-C exceptions use the Darwin LSDA call-site and action tables.
// Only the Objective-C exception class and typed/id catches are supported.
#include "unwind.h"
typedef void *Class;
typedef void (*Uncaught)(void *);
extern void *objc_retain(void *);
extern void objc_release(void *);
extern Class object_getClass(void *);
extern Class class_getSuperclass(Class);
extern Class objc_getClass(const char *);
extern int _Unwind_RaiseException(struct exception *);
static _Atomic(Uncaught) uncaught;
struct thrown { struct exception header; void *object; struct thrown *previous; };
static _Thread_local struct thrown *caught;
static const uint64_t tag = UINT64_C(0x434c4e474f424a43);
struct type_info { const void *vtable; const char *name; Class cls; };
const void *objc_ehtype_vtable[3];
const struct type_info OBJC_EHTYPE_id = {objc_ehtype_vtable + 2, "id", NULL};
Uncaught objc_setUncaughtExceptionHandler(Uncaught handler) { return atomic_exchange(&uncaught, handler); }
static void cleanup(int reason, struct exception *e) {
    (void)reason;
    struct thrown *t = (struct thrown *)e;
    objc_release(t->object);
    free(t);
}
void objc_exception_throw(void *object) {
    struct thrown *t = calloc(1, sizeof *t);
    if (!t) abort();
    t->header.tag = tag;
    t->header.cleanup = cleanup;
    t->object = objc_retain(object);
    _Unwind_RaiseException(&t->header);
    cleanup(0, &t->header);
    Uncaught handler = atomic_load(&uncaught);
    if (handler) handler(object);
    abort();
}
void objc_terminate(void) { abort(); }
void objc_exception_rethrow(void) {
    if (!caught) abort();
    // The cleanup landing pad ends this catch after the new throw has
    // retained the same object.
    objc_exception_throw(caught->object);
}
void *objc_begin_catch(struct exception *e) {
    struct thrown *t = (struct thrown *)e;
    if (!t || t->header.tag != tag) abort();
    t->previous = caught;
    caught = t;
    return t->object;
}
void objc_end_catch(void) {
    if (!caught) abort();
    struct thrown *t = caught;
    caught = t->previous;
    cleanup(0, &t->header);
}

static bool leb(const uint8_t **p, const uint8_t *end, int64_t *value, bool sign) {
    uint64_t n = 0;
    for (unsigned shift = 0; shift <= 56 && *p < end; shift += 7) {
        uint8_t byte = *(*p)++;
        n |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) {
            if (sign && (byte & 64)) n |= UINT64_MAX << (shift + 7);
            *value = (int64_t)n;
            return true;
        }
    }
    return false;
}

static bool catches(const struct thrown *e, const uint8_t *entry) {
    // DW_EH_PE_indirect | pcrel | sdata4. A zero offset means catch-all.
    int32_t off;
    memcpy(&off, entry, 4);
    if (!off) return true;
    const struct type_info *type;
    memcpy(&type, entry + off, sizeof type);
    if (!type || type == &OBJC_EHTYPE_id) return true;
    Class match = type->cls ? type->cls : objc_getClass(type->name);
    for (Class c = object_getClass(e->object); c; c = class_getSuperclass(c))
        if (match == c) return true;
    return false;
}

int __objc_personality_v0(int version, unsigned flags, uint64_t kind,
                          struct exception *e, struct cursor *c) {
    if (version != 1 || kind != tag || !c->lsda) return CONTINUE;
    const uint8_t *p = c->lsda, *end = c->end, *types = NULL;
    if (end - p < 4 || *p++ != 0xff) return FATAL; // implicit LPStart
    unsigned encoding = *p++;
    int64_t len;
    if (encoding != 0xff) {
        if (encoding != 0x9b || !leb(&p, end, &len, false) || len > end - p) return FATAL;
        types = p + len;
    }
    if (p == end || *p++ != 1 || !leb(&p, end, &len, false) || len > end - p) return FATAL;
    const uint8_t *actions = p + len;
    uint64_t pc = c->ip - 1 - c->region;
    while (p < actions) {
        int64_t start, bytes, pad, index;
        if (!leb(&p, actions, &start, false) || !leb(&p, actions, &bytes, false) ||
            !leb(&p, actions, &pad, false) || !leb(&p, actions, &index, false)) return FATAL;
        if (pc < (uint64_t)start || pc - start >= (uint64_t)bytes) continue;
        if (!pad) return CONTINUE;
        bool cleanup_pad = !index;
        int64_t selector = 0;
        const uint8_t *limit = types ? types : end;
        if (index && (limit < actions || index > limit - actions)) return FATAL;
        const uint8_t *entry = index ? actions + (index - 1) : NULL;
        for (unsigned i = 0; entry && i < 128; ++i) {
            int64_t filter, next;
            if (!leb(&entry, limit, &filter, true)) return FATAL;
            const uint8_t *origin = entry;
            if (!leb(&entry, limit, &next, true)) return FATAL;
            if (!filter) cleanup_pad = true;
            if (filter > 0) {
                if (!types || filter > (types - actions) / 4) return FATAL;
                if (catches((const struct thrown *)e, types - 4 * filter)) {
                    selector = filter;
                    break;
                }
            }
            if (!next) break;
            if (next < actions - origin || next >= limit - origin) return FATAL;
            entry = origin + next;
        }
        if (flags & SEARCH) return selector ? FOUND : CONTINUE;
        if (flags & HANDLER) {
            if (!selector) return FATAL;
        } else if (!cleanup_pad) return CONTINUE;
        c->result[0] = (uintptr_t)e;
        c->result[1] = selector;
        c->ip = c->region + pad;
        return INSTALL;
    }
    return CONTINUE;
}
