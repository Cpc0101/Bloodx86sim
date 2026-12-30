// Binary property lists, version 00. All offsets and scalars on disk are
// big-endian. Each object number is decoded once and can be shared.
#include "cf_internal.h"
enum { LIMIT = 16 << 20, OBJECTS = 1 << 18, DEPTH = 64 };
#include "buffer.h"
struct uid { struct base head; uint64_t index; };
Ref __bx_uid(uint64_t value) {
    struct uid *id = NEW(UID, uid);
    if (id) id->index = value;
    return id;
}
bool __bx_uid_value(Ref obj, uint64_t *value) {
    if (CFGetTypeID(obj) != UID || !value) return false;
    *value = ((const struct uid *)obj)->index;
    return true;
}
static bool put(struct buffer *buf, uint64_t v, unsigned n) {
    if (!room(buf, n)) return false;
    for (unsigned i = n; i; --i) buf->p[buf->size++] = v >> (8 * (i - 1));
    return true;
}
static unsigned width(uint64_t n) {
    return n <= UINT8_MAX ? 1 : n <= UINT16_MAX ? 2 : n <= UINT32_MAX ? 4 : 8;
}
static bool integer(struct buffer *buf, uint64_t value) {
    unsigned n = width(value);
    return put(buf, 0x10 | __builtin_ctz(n), 1) && put(buf, value, n);
}
static bool count(struct buffer *buf, unsigned tag, size_t n) {
    return n < 15 ? put(buf, tag | n, 1) : put(buf, tag | 15, 1) && integer(buf, n);
}

struct record { Ref value; uint32_t children, offset; };
struct table { struct record *records; size_t count, capacity; };
static bool append(struct table *table, Ref r) {
    r = bx_canonical(r);
    if (!r || table->count == OBJECTS) return false;
    if (table->count == table->capacity) {
        size_t n = table->capacity ? table->capacity * 2 : 64;
        void *p = realloc(table->records, n * sizeof *table->records);
        if (!p) return false;
        table->records = p;
        table->capacity = n;
    }
    table->records[table->count++] = (struct record){.value = r};
    return true;
}
// Number children consecutively, keys before values for a dictionary.
// Limit breadth and depth even for cycles in caller-supplied mutable data.
static bool flatten(struct table *table, Ref root) {
    if (!append(table, root)) return false;
    size_t i = 0;
    for (unsigned depth = 0; i < table->count; ++depth) {
        if (depth >= DEPTH) return false;
        for (size_t end = table->count; i < end; ++i) {
            Ref obj = table->records[i].value;
            Type type = CFGetTypeID(obj);
            if (type != ARRAY && type != DICT) continue;
            const struct vector *v = obj;
            table->records[i].children = table->count;
            if (type == ARRAY) {
                for (size_t j = 0; j < v->size; ++j)
                    if (!append(table, ((Ref *)v->items)[j])) return false;
            } else {
                const struct pair *items = v->items;
                for (size_t j = 0; j < v->size; ++j)
                    if (CFGetTypeID(items[j].key) != STRING || !append(table, items[j].key)) return false;
                for (size_t j = 0; j < v->size; ++j)
                    if (!append(table, items[j].value)) return false;
            }
        }
    }
    return true;
}
static bool emit(struct buffer *buf, const struct record *rec, unsigned ref_size) {
    Ref obj = rec->value;
    Type type = CFGetTypeID(obj);
    switch (type) {
    case UID: {
        uint64_t index = ((const struct uid *)obj)->index;
        unsigned n = width(index);
        return put(buf, 0x80 | (n - 1), 1) && put(buf, index, n);
    }
    case BOOLEAN: return put(buf, CFBooleanGetValue(obj) ? 9 : 8, 1);
    case NUMBER: case DATE: {
        struct number tmp;
        const struct number *num = bx_number(obj, &tmp);
        if (num->kind == REAL) return put(buf, type == DATE ? 0x33 : 0x23, 1) && put(buf, num->u, 8);
        if (num->kind == UNSIGNED && num->u > INT64_MAX)
            return put(buf, 0x14, 1) && put(buf, 0, 8) && put(buf, num->u, 8);
        return integer(buf, num->u);
    }
    case DATA: return count(buf, 0x40, CFDataGetLength(obj)) &&
                      raw(buf, CFDataGetBytePtr(obj), CFDataGetLength(obj));
    case STRING: {
        size_t n = CFStringGetLength(obj);
        const char *ptr = CFStringGetCStringPtr(obj, 0x600);
        if (ptr) return count(buf, 0x50, n) && raw(buf, ptr, n);
        if (n > LIMIT / 2 || !count(buf, 0x60, n) || !room(buf, n * 2)) return false;
        uint16_t *units = malloc(n * 2);
        if (!units || !bx_utf16(obj, units, n)) { free(units); return false; }
        for (size_t i = 0; i < n; ++i) put(buf, units[i], 2);
        free(units);
        return true;
    }
    case ARRAY: case DICT: {
        size_t len = ((const struct vector *)obj)->size;
        if (!count(buf, type == ARRAY ? 0xa0 : 0xd0, len)) return false;
        if (type == DICT) len *= 2;
        for (size_t i = 0; i < len; ++i)
            if (!put(buf, rec->children + i, ref_size)) return false;
        return true;
    }
    default: return false;
    }
}

Ref CFPropertyListCreateData(Ref allocator, Ref root, Index format, unsigned long options, Ref *error) {
    if (error) *error = NULL;
    if (format != 200 || options) return NULL;
    struct table table = {0};
    struct buffer buf = {0};
    Ref data = NULL;
    if (!flatten(&table, root) || !raw(&buf, "bplist00", 8)) goto done;
    unsigned refs = width(table.count);
    for (size_t i = 0; i < table.count; ++i) {
        table.records[i].offset = buf.size;
        if (!emit(&buf, &table.records[i], refs)) goto done;
    }
    size_t base = buf.size;
    unsigned offsets = width(base);
    for (size_t i = 0; i < table.count; ++i)
        if (!put(&buf, table.records[i].offset, offsets)) goto done;
    if (put(&buf, (offsets << 8) | refs, 8) && put(&buf, table.count, 8) &&
        put(&buf, 0, 8) && put(&buf, base, 8)) data = CFDataCreate(allocator, buf.p, buf.size);
done:
    free(buf.p);
    free(table.records);
    return data;
}

struct reader {
    const uint8_t *data;
    size_t end, objects, budget;
    unsigned refs, offsets;
    struct entry { Ref obj; bool visiting; } *cache;
};
static uint64_t get(const uint8_t *p, unsigned bytes) {
    uint64_t n = 0;
    while (bytes--) n = (n << 8) | *p++;
    return n;
}

static Ref decode(struct reader *r, uint64_t id, unsigned depth);
static Ref collection(struct reader *r, const uint8_t *p, size_t n, bool dict, unsigned depth) {
    if (n > OBJECTS || n * (dict ? 2 : 1) > r->budget) return NULL;
    r->budget -= n * (dict ? 2 : 1);
    void *v = dict ? CFDictionaryCreateMutable(NULL, n, kCFTypeDictionaryKeyCallBacks,
                                               kCFTypeDictionaryValueCallBacks)
                   : CFArrayCreateMutable(NULL, n, kCFTypeArrayCallBacks);
    if (!v) return NULL;
    for (size_t i = 0; i < n; ++i) {
        Ref item = decode(r, get(p + i * r->refs, r->refs), depth + 1);
        if (!item) goto fail;
        if (dict) {
            if (CFGetTypeID(item) != STRING) goto fail;
            Ref value = decode(r, get(p + (n + i) * r->refs, r->refs), depth + 1);
            if (!value) goto fail;
            CFDictionarySetValue(v, item, value);
        } else CFArrayAppendValue(v, item);
    }
    if (((struct vector *)v)->size == n) return v;
fail:
    CFRelease(v);
    return NULL;
}

static Ref record(struct reader *r, size_t offset, unsigned depth) {
    if (offset < 8 || offset >= r->end) return NULL;
    const uint8_t *p = r->data + offset;
    unsigned tag = *p++, lo = tag & 15;
    size_t bytes = r->end - offset - 1;
    if ((tag >> 4) == 8) return lo < 8 && lo < bytes ? __bx_uid(get(p, lo + 1)) : NULL;
    if (tag == 8 || tag == 9) return tag == 8 ? kCFBooleanFalse : kCFBooleanTrue;
    if ((tag >> 4) == 1) {
        unsigned w = 1u << lo;
        if (w > bytes || w > 16) return NULL;
        if (w == 16) {
            uint64_t high = get(p, 8), low = get(p + 8, 8);
            if (!high) return __bx_unsigned_number(low);
            if (high != UINT64_MAX || low <= INT64_MAX) return NULL;
            return CFNumberCreate(NULL, 4, &low);
        }
        uint64_t v = get(p, w);
        return CFNumberCreate(NULL, 4, &v);
    }
    if (tag == 0x22 && bytes >= 4) {
        uint32_t bits = get(p, 4);
        return CFNumberCreate(NULL, 5, &bits);
    }
    if ((tag == 0x23 || tag == 0x33) && bytes >= 8) {
        union { uint64_t bits; double real; } value = {.bits = get(p, 8)};
        return tag == 0x33 ? CFDateCreate(NULL, value.real) : CFNumberCreate(NULL, 6, &value.real);
    }
    unsigned type = tag >> 4;
    if (type != 4 && type != 5 && type != 6 && type != 10 && type != 13) return NULL;
    uint64_t n = lo;
    if (lo == 15) {
        if (!bytes || *p < 0x10 || *p > 0x13) return NULL;
        unsigned w = 1u << (*p++ & 15);
        if (bytes < 1 + w) return NULL;
        n = get(p, w);
        p += w;
        bytes -= 1 + w;
    }
    unsigned stride = type == 6 ? 2 : type == 10 ? r->refs : type == 13 ? 2 * r->refs : 1;
    if (n > bytes / stride) return NULL;
    if (type >= 10) return collection(r, p, n, type == 13, depth);
    if (n * stride > r->budget) return NULL;
    r->budget -= n * stride;
    if (type == 4) return CFDataCreate(NULL, p, n);
    if (type == 5) return CFStringCreateWithBytes(NULL, p, n, 0x600, false);
    uint16_t *units = malloc(n * 2);
    if (n && !units) return NULL;
    for (size_t i = 0; i < n; ++i) units[i] = get(p + 2 * i, 2);
    Ref result = CFStringCreateWithCharacters(NULL, units, n);
    free(units);
    return result;
}
static Ref decode(struct reader *r, uint64_t id, unsigned depth) {
    if (id >= r->objects || depth >= DEPTH || r->cache[id].visiting) return NULL;
    struct entry *entry = &r->cache[id];
    if (!entry->obj) {
        entry->visiting = true;
        entry->obj = record(r, get(r->data + r->end + id * r->offsets, r->offsets), depth);
        entry->visiting = false;
    }
    return entry->obj;
}
Ref bx_binary_read(const uint8_t *p, size_t len) {
    if (!p || len < 42 || len > LIMIT || memcmp(p, "bplist00", 8)) return NULL;
    const uint8_t *trailer = p + len - 32;
    struct reader r = {.data = p, .offsets = trailer[6], .refs = trailer[7],
                       .objects = get(trailer + 8, 8), .end = get(trailer + 24, 8), .budget = LIMIT};
    if (!r.offsets || r.offsets > 8 || !r.refs || r.refs > 8 || !r.objects ||
        r.objects > OBJECTS || r.end < 9 || r.end > len - 32 ||
        r.objects * r.offsets != len - 32 - r.end) return NULL;
    r.cache = calloc(r.objects, sizeof *r.cache);
    if (!r.cache) return NULL;
    Ref result = CFRetain(decode(&r, get(trailer + 16, 8), 0));
    for (size_t i = 0; i < r.objects; ++i) CFRelease(r.cache[i].obj);
    free(r.cache);
    return result;
}
