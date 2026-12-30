// Small guest-side CF runtime for headless Simulator components.
#include "cf_internal.h"
static const struct runtime_class *classes[256];
static atomic_uint next = FIRST_DYNAMIC;
void *__CFConstantStringClassReference[1];
const uintptr_t kCFTypeArrayCallBacks[5], kCFTypeDictionaryKeyCallBacks[6], kCFTypeDictionaryValueCallBacks[5];

Type _CFRuntimeRegisterClass(const struct runtime_class *cls) {
    if (!cls || !cls->name) return 0;
    unsigned id = atomic_fetch_add(&next, 1);
    if (id >= 256) return 0;
    classes[id] = cls;
    return id;
}

void *_CFRuntimeCreateInstance(Ref allocator, Type t, Index extra, const unsigned char *category) {
    (void)allocator;
    (void)category;
    if (!t || t >= 256 || (t >= FIRST_DYNAMIC && !classes[t]) || extra < 0) return NULL;
    struct base *obj = calloc(1, sizeof *obj + extra);
    if (!obj) return NULL;
    obj->type = (unsigned)t;
    atomic_init(&obj->count, 1);
    if (classes[t] && classes[t]->init) classes[t]->init(obj);
    return obj;
}

static Ref (*retain_obj)(Ref);
static void (*release_obj)(Ref);
static Index (*objc_count)(Ref);
static void (*weak_clear)(void *);
void __bx_bridge_refs(Ref (*retain)(Ref), void (*release)(Ref), Index (*count)(Ref), void (*weak)(void *)) {
    objc_count = count;
    weak_clear = weak;
    retain_obj = retain;
    release_obj = release;
}
static bool objc(Ref r) { return r && !bx_tagged(r) && ((const struct base *)r)->isa && !constant(r); }
Type CFGetTypeID(Ref r) {
    r = bx_canonical(r);
    if (bx_tagged(r)) return NUMBER;
    return !r || objc(r) ? 0 : constant(r) ? STRING : ((const struct base *)r)->type;
}
Type CFStringGetTypeID(void) { return STRING; }
Type CFArrayGetTypeID(void) { return ARRAY; }
Type CFNumberGetTypeID(void) { return NUMBER; }
Type CFDictionaryGetTypeID(void) { return DICT; }
Type CFDataGetTypeID(void) { return DATA; }

static bool immortal(Ref r) { return bx_tagged(r) || constant(r) || r == kCFBooleanTrue || r == kCFBooleanFalse; }

Ref CFRetain(Ref r) {
    if (objc(r)) return retain_obj ? retain_obj(r) : r;
    if (r && !immortal(r)) atomic_fetch_add(&((struct base *)r)->count, 1);
    return r;
}
Index CFGetRetainCount(Ref r) {
    if (objc(r)) return objc_count ? objc_count(r) : 0;
    return !r ? 0 : immortal(r) ? __LONG_MAX__ : atomic_load(&((const struct base *)r)->count);
}
void CFRelease(Ref r) {
    if (objc(r)) { if (release_obj) release_obj(r); return; }
    if (!r || immortal(r) || atomic_fetch_sub(&((struct base *)r)->count, 1) != 1) return;
    if (weak_clear) weak_clear((void *)r);
    Type t = CFGetTypeID(r);
    if (t == STRING) bx_string_free(r);
    if (t == ARRAY || t == DATA || t == DICT) {
        const struct vector *v = r;
        if (t == ARRAY && v->values) {
            for (size_t i = 0; i < v->size; ++i) CFRelease(((Ref *)v->items)[i]);
        }
        if (t == DICT) {
            const struct pair *pairs = v->items;
            for (size_t i = 0; i < v->size; ++i) {
                if (v->keys) CFRelease(pairs[i].key);
                if (v->values) CFRelease(pairs[i].value);
            }
        }
        free(v->index);
        free(v->items);
    }
    if (t < 256 && classes[t] && classes[t]->finalize) classes[t]->finalize(r);
    free((void *)r);
}

bool CFEqual(Ref a, Ref b) {
    a = bx_canonical(a);
    b = bx_canonical(b);
    if (a == b) return true;
    Type t = CFGetTypeID(a);
    if (!t || t != CFGetTypeID(b)) return false;
    if (t == UID) {
        uint64_t x, y;
        return __bx_uid_value(a, &x) && __bx_uid_value(b, &y) && x == y;
    }
    if (t == STRING) {
        size_t n = bx_utf8_size(a);
        const char *x = CFStringGetCStringPtr(a, UTF8), *y = CFStringGetCStringPtr(b, UTF8);
        return x && y && n == bx_utf8_size(b) && !memcmp(x, y, n);
    }
    if (t == NUMBER || t == DATE) {
        struct number u, v;
        const struct number *x = bx_number(a, &u), *y = bx_number(b, &v);
        if (x->kind == REAL || y->kind == REAL) {
            if (x->kind == REAL && y->kind == REAL) return x->real == y->real;
            double value;
            return CFNumberGetValue(x->kind == REAL ? b : a, 6, &value) &&
                   value == (x->kind == REAL ? x : y)->real;
        }
        return x->u == y->u && (x->kind == y->kind || x->u <= INT64_MAX);
    }
    if (t == DICT) {
        const struct vector *s = a, *u = b;
        if (s->size != u->size) return false;
        struct pair *pairs = s->items;
        for (size_t i = 0; i < s->size; ++i) {
            Ref value;
            if (!CFDictionaryGetValueIfPresent(b, pairs[i].key, &value) ||
                !CFEqual(value, pairs[i].value)) return false;
        }
        return true;
    }
    if (t == DATA || t == ARRAY) {
        const struct vector *s = a, *u = b;
        if (s->size != u->size) return false;
        if (t == DATA) return !s->size || !memcmp(s->items, u->items, s->size);
        for (size_t i = 0; i < s->size; ++i)
            if (!CFEqual(((Ref *)s->items)[i], ((Ref *)u->items)[i])) return false;
        return true;
    }
    return t < 256 && classes[t] && classes[t]->equal && classes[t]->equal(a, b);
}

Ref CFCopyDescription(Ref r) {
    r = bx_canonical(r);
    Type t = CFGetTypeID(r);
    if (t == STRING) return CFRetain(r);
    if (t == BOOLEAN) return CFBooleanGetValue(r) ? BX_STRING("1") : BX_STRING("0");
    if (t == NUMBER || t == DATE) {
        struct number tmp;
        const struct number *n = bx_number(r, &tmp);
        if (n->kind == REAL) return CFStringCreateWithFormat(NULL, NULL, BX_STRING("%g"), n->real);
        if (n->kind == UNSIGNED) return CFStringCreateWithFormat(NULL, NULL, BX_STRING("%llu"), n->u);
        return CFStringCreateWithFormat(NULL, NULL, BX_STRING("%lld"), n->value);
    }
    if (!r) return BX_STRING("(null)");
    if (t < 256 && classes[t] && classes[t]->description) return classes[t]->description(r);
    return CFStringCreateWithFormat(NULL, NULL, BX_STRING("<CFType %p>"), r);
}

static bool grow(struct vector *v, size_t count, size_t size) {
    if (count <= v->capacity) return true;
    if (count > SIZE_MAX / 2 / size) return false;
    size_t n = count < 4 ? 4 : count * 2;
    void *p = realloc(v->items, size * n);
    if (!p) return false;
    v->items = p;
    v->capacity = n;
    return true;
}

static void *vector(Type type, Index capacity, size_t size, bool keys, bool values) {
    if (capacity < 0) return NULL;
    struct vector *v = NEW(type, vector);
    if (!v || !grow(v, capacity, size)) { CFRelease(v); return NULL; }
    v->keys = keys;
    v->values = values;
    return v;
}

void *CFArrayCreateMutable(Ref allocator, Index capacity, Ref callbacks) {
    (void)allocator;
    return vector(ARRAY, capacity, sizeof(Ref), false, callbacks != NULL);
}
static struct vector *writable(void *obj, Type t) {
    struct vector *v = obj;
    if (v != bx_canonical(v) || CFGetTypeID(v) != t || v->immutable) return NULL;
    return v;
}

void CFArrayInsertValueAtIndex(void *array, Index idx, Ref item) {
    struct vector *v = writable(array, ARRAY);
    if (!v || (size_t)idx > v->size || !grow(v, v->size + 1, sizeof(Ref))) return;
    Ref *items = v->items;
    if ((size_t)idx < v->size) memmove(items+idx+1, items+idx, (v->size-idx)*sizeof(*items));
    items[idx] = v->values ? CFRetain(item) : item;
    ++v->size;
    ++v->mutations;
}
void CFArrayAppendValue(void *array, Ref item) {
    struct vector *v = writable(array, ARRAY);
    if (v) CFArrayInsertValueAtIndex(v, v->size, item);
}
void CFArraySetValueAtIndex(void *array, Index idx, Ref item) {
    struct vector *v = writable(array, ARRAY);
    if (!v || (size_t)idx > v->size) return;
    if ((size_t)idx == v->size) { CFArrayAppendValue(v, item); return; }
    Ref *items = v->items, old = items[idx];
    items[idx] = v->values ? CFRetain(item) : item;
    ++v->mutations;
    if (v->values) CFRelease(old);
}
void CFArrayExchangeValuesAtIndices(void *array, Index first, Index second) {
    struct vector *v = writable(array, ARRAY);
    if (!v || (size_t)first >= v->size || (size_t)second >= v->size) return;
    Ref *items = v->items, old = items[first];
    items[first] = items[second];
    items[second] = old;
    ++v->mutations;
}
void CFArrayRemoveValueAtIndex(void *array, Index idx) {
    struct vector *v = writable(array, ARRAY);
    if (!v || (size_t)idx >= v->size) return;
    ++v->mutations;
    Ref *items = v->items, old = items[idx];
    size_t remaining = --v->size - idx;
    if (remaining) memmove(items+idx, items+idx+1, remaining*sizeof(*items));
    if (v->values) CFRelease(old);
}
void CFArrayRemoveAllValues(void *array) {
    struct vector *v = writable(array, ARRAY);
    if (v) while (v->size) CFArrayRemoveValueAtIndex(v, v->size-1);
}
void *CFArrayCreateMutableCopy(Ref allocator, Index capacity, Ref array) {
    const struct vector *src = bx_canonical(array);
    if (CFGetTypeID(src) != ARRAY || capacity < 0) return NULL;
    struct vector *v = CFArrayCreateMutable(allocator, (size_t)capacity > src->size ? (size_t)capacity : src->size,
                                           src->values ? kCFTypeArrayCallBacks : NULL);
    if (v) for (size_t i = 0; i < src->size; ++i) CFArrayAppendValue(v, ((Ref *)src->items)[i]);
    return v;
}
Ref CFArrayCreateCopy(Ref allocator, Ref array) {
    const struct vector *src = bx_canonical(array);
    if (CFGetTypeID(src) != ARRAY) return NULL;
    if (src->immutable) return CFRetain(array);
    struct vector *v = CFArrayCreateMutableCopy(allocator, 0, array);
    if (v) v->immutable = true;
    return v;
}
Ref CFArrayCreate(Ref allocator, const Ref *items, Index n, Ref callbacks) {
    if (n && !items) return NULL;
    struct vector *v = CFArrayCreateMutable(allocator, n, callbacks);
    if (v) {
        for (Index i = 0; i < n; ++i) CFArrayAppendValue(v, items[i]);
        v->immutable = true;
    }
    return v;
}
Index CFArrayGetCount(Ref r) {
    r = bx_canonical(r);
    return CFGetTypeID(r) == ARRAY ? ((const struct vector *)r)->size : 0;
}
Ref CFArrayGetValueAtIndex(Ref array, Index i) {
    const struct vector *v = bx_canonical(array);
    if (CFGetTypeID(v) != ARRAY || (size_t)i >= v->size) return NULL;
    return ((Ref *)v->items)[i];
}

void *CFDictionaryCreateMutable(Ref allocator, Index capacity, Ref keys, Ref values) {
    (void)allocator;
    return vector(DICT, capacity, sizeof(struct pair), keys != NULL, values != NULL);
}
// Keep insertion order for enumeration and serialization. Small dictionaries
// avoid the index entirely. Equal non-string keys share a hash bucket.
static uint32_t hash_key(const struct vector *v, Ref key) {
    if (!v->keys) return (uintptr_t)key >> 4;
    if (CFGetTypeID(key) != STRING) return 0;
    const unsigned char *s = (const unsigned char *)CFStringGetCStringPtr(key, UTF8);
    uint32_t h = 2166136261u;
    if (s) for (size_t n = bx_utf8_size(key); n; --n) h = (h ^ *s++) * 16777619u;
    return h;
}
static void index_pair(struct vector *v, size_t i) {
    Ref key = ((struct pair *)v->items)[i].key;
    size_t pos = hash_key(v, key) & v->mask;
    while (v->index[pos]) pos = (pos + 1) & v->mask;
    v->index[pos] = i + 1;
}
static bool reserve_index(struct vector *v) {
    if (v->size < 8 || v->size * 2 <= v->mask) return true;
    if (v->size > UINT32_MAX / 4) return false;
    size_t n = v->index ? 2 * (v->mask + 1) : 32;
    uint32_t *index = calloc(n, sizeof *index);
    if (!index) return false;
    free(v->index);
    v->mask = n - 1;
    v->index = index;
    for (size_t i = 0; i < v->size; ++i) index_pair(v, i);
    return true;
}
static struct pair *find(const struct vector *v, Ref key) {
    struct pair *table = v->items;
    size_t pos = v->index ? hash_key(v, key) & v->mask : 0;
    for (size_t i = 0; i < v->size; ++i) {
        if (v->index && !v->index[pos]) break;
        struct pair *p = table + (v->index ? v->index[pos] - 1 : i);
        if (p->key == key || (v->keys && CFEqual(p->key, key))) return p;
        pos = (pos + 1) & v->mask;
    }
    return NULL;
}
bool CFDictionaryGetValueIfPresent(Ref dict, Ref key, Ref *value) {
    dict = bx_canonical(dict);
    if (CFGetTypeID(dict) != DICT) return false;
    struct pair *p = find(dict, key);
    if (p && value) *value = p->value;
    return p != NULL;
}
Ref CFDictionaryGetValue(Ref dict, Ref key) {
    Ref value = NULL;
    CFDictionaryGetValueIfPresent(dict, key, &value);
    return value;
}
void CFDictionarySetValue(void *dict, Ref key, Ref value) {
    struct vector *v = writable(dict, DICT);
    if (!v) return;
    struct pair *item = find(v, key);
    if (!item) {
        if (!reserve_index(v) || !grow(v, v->size + 1, sizeof *item)) return;
        item = (struct pair *)v->items + v->size++;
        item->key = v->keys ? CFRetain(key) : key;
        item->value = NULL;
        if (v->index) index_pair(v, v->size - 1);
    }
    ++v->mutations;
    Ref old = item->value;
    item->value = v->values ? CFRetain(value) : value;
    if (v->values) CFRelease(old);
}
static void remove_pair(struct vector *v, struct pair *item) {
    struct pair old = *item;
    size_t i = item - (struct pair *)v->items;
    if (i + 1 < v->size) memmove(item, item+1, (v->size-i-1)*sizeof(*item));
    --v->size;
    ++v->mutations;
    // Delete before releasing user objects. Their dealloc may read the map.
    if (v->index) {
        memset(v->index, 0, (v->mask+1)*sizeof(*v->index));
        for (size_t n = 0; n < v->size; ++n) index_pair(v, n);
    }
    if (v->keys) CFRelease(old.key);
    if (v->values) CFRelease(old.value);
}
void CFDictionaryRemoveValue(void *dict, Ref key) {
    struct vector *v = writable(dict, DICT);
    struct pair *p = v ? find(v, key) : NULL;
    if (p) remove_pair(v, p);
}
void CFDictionaryRemoveAllValues(void *dict) {
    struct vector *v = writable(dict, DICT);
    if (!v || !v->size) return;
    struct pair *pairs = v->items;
    size_t n = v->size;
    free(v->index);
    v->index = NULL;
    v->mask = v->size = v->capacity = 0;
    v->items = NULL;
    ++v->mutations;
    for (size_t i = 0; i < n; ++i) {
        if (v->keys) CFRelease(pairs[i].key);
        if (v->values) CFRelease(pairs[i].value);
    }
    free(pairs);
}
void *CFDictionaryCreateMutableCopy(Ref allocator, Index capacity, Ref dict) {
    const struct vector *src = bx_canonical(dict);
    if (CFGetTypeID(src) != DICT || capacity < 0) return NULL;
    struct vector *v = CFDictionaryCreateMutable(allocator, (size_t)capacity > src->size ? (size_t)capacity : src->size,
        src->keys ? kCFTypeDictionaryKeyCallBacks : NULL, src->values ? kCFTypeDictionaryValueCallBacks : NULL);
    if (!v) return NULL;
    const struct pair *items = src->items;
    for (size_t i = 0; i < src->size; ++i) CFDictionarySetValue(v, items[i].key, items[i].value);
    if (v->size != src->size) { CFRelease(v); return NULL; }
    return v;
}
Ref CFDictionaryCreateCopy(Ref allocator, Ref dict) {
    const struct vector *src = bx_canonical(dict);
    if (CFGetTypeID(src) != DICT) return NULL;
    if (src->immutable) return CFRetain(dict);
    struct vector *v = CFDictionaryCreateMutableCopy(allocator, 0, dict);
    if (v) v->immutable = true;
    return v;
}
Ref CFDictionaryCreate(Ref allocator, const Ref *keys, const Ref *values, Index n, Ref kc, Ref vc) {
    if (n && (!keys || !values)) return NULL;
    struct vector *d = CFDictionaryCreateMutable(allocator, n, kc, vc);
    if (d) {
        for (Index i = 0; i < n; ++i) CFDictionarySetValue(d, keys[i], values[i]);
        d->immutable = true;
    }
    return d;
}

void *CFDataCreateMutable(Ref allocator, Index capacity) {
    (void)allocator;
    return vector(DATA, capacity, 1, false, false);
}
void CFDataAppendBytes(void *data, const unsigned char *bytes, Index n) {
    struct vector *v = data;
    if (CFGetTypeID(v) != DATA || n <= 0 || !bytes || !grow(v, v->size + n, 1)) return;
    memcpy((char *)v->items + v->size, bytes, n);
    v->size += n;
}
const unsigned char *CFDataGetBytePtr(Ref r) {
    return CFGetTypeID(r) == DATA ? ((const struct vector *)r)->items : NULL;
}
Index CFDataGetLength(Ref r) {
    return CFGetTypeID(r) == DATA ? ((const struct vector *)r)->size : 0;
}

Ref CFDataCreate(Ref allocator, const uint8_t *bytes, Index n) {
    if (n < 0 || (n && !bytes)) return NULL;
    void *data = CFDataCreateMutable(allocator, n);
    if (data && n) CFDataAppendBytes(data, bytes, n);
    return data;
}
Ref __bx_key_at(Ref dict, size_t index) {
    const struct vector *v = bx_canonical(dict);
    if (CFGetTypeID(v) != DICT || index >= v->size) return NULL;
    return ((const struct pair *)v->items)[index].key;
}
Index CFDictionaryGetCount(Ref dict) {
    dict = bx_canonical(dict);
    return CFGetTypeID(dict) == DICT ? ((const struct vector *)dict)->size : 0;
}
void CFDictionaryGetKeysAndValues(Ref dict, Ref *keys, Ref *values) {
    dict = bx_canonical(dict);
    if (CFGetTypeID(dict) != DICT) return;
    const struct vector *v = dict;
    const struct pair *p = v->items;
    for (size_t i = 0; i < v->size; ++i) {
        if (keys) keys[i] = p[i].key;
        if (values) values[i] = p[i].value;
    }
}
