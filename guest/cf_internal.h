#ifndef BLOOD_CF_INTERNAL_H
#define BLOOD_CF_INTERNAL_H
#include "cf.h"
enum { STRING = 1, NUMBER, ARRAY, DICT, DATA, BOOLEAN, DATE, UID, IMMUTABLE_ARRAY, IMMUTABLE_DICT, FIRST_DYNAMIC };
enum { SIGNED, UNSIGNED, REAL };
struct number {
    struct base head;
    union { int64_t value; uint64_t u; double real; };
    unsigned kind;
};
static inline const struct number *bx_number(Ref r, struct number *tmp) {
    if (!bx_tagged(r)) return r;
    *tmp = (struct number){.head.type = NUMBER, .value = (int32_t)(uintptr_t)r};
    return tmp;
}
struct pair { Ref key, value; };
struct vector {
    struct base head;
    void *items;
    size_t size, capacity;
    bool keys, values, immutable;
    unsigned long mutations;
    uint32_t *index;
    size_t mask;
};
#define NEW(t, tag) _CFRuntimeCreateInstance(NULL, t, sizeof(struct tag) - sizeof(struct base), NULL)
extern void *__CFConstantStringClassReference[];
static inline bool constant(Ref r) {
    return r && !bx_tagged(r) && ((const struct base *)r)->isa == __CFConstantStringClassReference;
}
size_t bx_utf8_size(Ref);
bool bx_utf16(Ref, uint16_t *, size_t);
void bx_string_free(Ref);
Ref bx_binary_read(const uint8_t *, size_t);
#endif
