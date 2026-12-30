#include "cf_internal.h"
static const struct number yes = {.head.type = BOOLEAN, .value = 1};
static const struct number no = {.head.type = BOOLEAN};
Ref const kCFBooleanTrue = &yes, kCFBooleanFalse = &no;
Type CFBooleanGetTypeID(void) { return BOOLEAN; }
bool CFBooleanGetValue(Ref r) { return r == &yes; }
Type CFDateGetTypeID(void) { return DATE; }
const double kCFAbsoluteTimeIntervalSince1970 = 978307200.0;
Ref CFDateCreate(Ref allocator, double t) {
    (void)allocator;
    struct number *obj = NEW(DATE, number);
    if (obj) { obj->real = t; obj->kind = REAL; }
    return obj;
}
double CFDateGetAbsoluteTime(Ref r) {
    return CFGetTypeID(r) == DATE ? ((const struct number *)r)->real : 0;
}

static unsigned width(Index kind) {
    switch (kind) {
    case 1: case 7: return 1;
    case 2: case 8: return 2;
    case 3: case 5: case 9: case 12: return 4;
    case 4: case 6: case 10: case 11: case 13: case 14: case 15: case 16: return 8;
    default: return 0;
    }
}
static bool floating(Index kind) { return kind == 5 || kind == 6 || kind == 12 || kind == 13 || kind == 16; }
Ref CFNumberCreate(Ref allocator, Index kind, const void *bytes) {
    (void)allocator;
    unsigned n = width(kind);
    if (!n || !bytes) return NULL;
    struct number *obj = NEW(NUMBER, number);
    if (!obj) return NULL;
    if (floating(kind)) {
        obj->kind = REAL;
        if (n == 4) {
            float f;
            memcpy(&f, bytes, 4);
            obj->real = f;
        } else memcpy(&obj->real, bytes, 8);
    } else {
        memcpy(&obj->value, bytes, n);
        unsigned shift = (8 - n) * 8;
        obj->value = (int64_t)((uint64_t)obj->value << shift) >> shift;
    }
    return obj;
}
Ref __bx_unsigned_number(uint64_t value) {
    struct number *obj = NEW(NUMBER, number);
    if (obj) { obj->kind = UNSIGNED; obj->u = value; }
    return obj;
}
uint64_t __bx_unsigned_value(Ref r) {
    r = bx_canonical(r);
    struct number tmp;
    const struct number *obj = bx_number(r, &tmp);
    if (CFGetTypeID(r) != NUMBER && CFGetTypeID(r) != BOOLEAN) return 0;
    if (obj->kind != REAL) return obj->u;
    if (obj->real >= 0 && obj->real < 0x1p64) return (uint64_t)obj->real;
    if (obj->real < 0 && obj->real >= -0x1p63) return (int64_t)obj->real;
    return 0;
}
bool CFNumberIsFloatType(Ref r) {
    r = bx_canonical(r);
    return !bx_tagged(r) && CFGetTypeID(r) == NUMBER && ((const struct number *)r)->kind == REAL;
}
bool CFNumberGetValue(Ref r, Index kind, void *bytes) {
    unsigned n = width(kind);
    if (!n || !bytes || (CFGetTypeID(r) != NUMBER && CFGetTypeID(r) != BOOLEAN)) return false;
    r = bx_canonical(r);
    struct number tmp;
    const struct number *obj = bx_number(r, &tmp);
    if (floating(kind)) {
        double d = obj->kind == REAL ? obj->real : obj->kind == UNSIGNED ? (double)obj->u : (double)obj->value;
        if (n == 4) {
            float f = (float)d;
            memcpy(bytes, &f, 4);
            if ((double)f != d) return false;
        } else memcpy(bytes, &d, 8);
        if (obj->kind == REAL) return true;
        if (obj->kind == UNSIGNED) return d < 0x1p64 && (uint64_t)d == obj->u;
        return d < 0x1p63 && (int64_t)d == obj->value;
    }
    int64_t v = (int64_t)__bx_unsigned_value(r);
    memcpy(bytes, &v, n);
    if (obj->kind == UNSIGNED && v < 0) return false;
    if (obj->kind == REAL && (double)v != obj->real) return false;
    unsigned shift = (8 - n) * 8;
    return (int64_t)((uint64_t)v << shift) >> shift == v;
}
