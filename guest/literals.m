// Clang's static ObjC literals use a different representation from CF
// heap objects. Leave the image read-only and cache one immutable view per
// literal, including for clients using the CoreFoundation interface.
#include "objc_abi.h"

@interface NSConstantIntegerNumber : NSNumber @end
@interface NSConstantFloatNumber : NSNumber @end
@interface NSConstantDoubleNumber : NSNumber @end
@interface NSConstantArray : NSArray @end
@interface NSConstantDictionary : NSDictionary @end
@implementation NSConstantIntegerNumber @end
@implementation NSConstantFloatNumber @end
@implementation NSConstantDoubleNumber @end
@implementation NSConstantArray @end
@implementation NSConstantDictionary @end
static Class integer, real32, real64, array, dictionary, mutable_string;
struct literal_array { Class isa; uint64_t count; const Ref *elements; };
struct literal_dict { Class isa; uint64_t count, capacity; const Ref *keys, *values; };
struct literal_integer { Class isa; const char *type; uint64_t value; };
struct literal_array __NSArray0__struct;
struct literal_dict __NSDictionary0__struct;
Ref const __NSArray0__ = &__NSArray0__struct;
Ref const __NSDictionary0__ = &__NSDictionary0__struct;

__attribute__((constructor)) static void classes(void) {
    mutable_string = objc_getClass("NSMutableString");
    integer = objc_getClass("NSConstantIntegerNumber");
    real32 = objc_getClass("NSConstantFloatNumber");
    real64 = objc_getClass("NSConstantDoubleNumber");
    array = objc_getClass("NSConstantArray");
    dictionary = objc_getClass("NSConstantDictionary");
    __NSArray0__struct.isa = array;
    __NSDictionary0__struct.isa = dictionary;
    __bx_literal_class(integer);
    __bx_literal_class(real32);
    __bx_literal_class(real64);
    __bx_literal_class(array);
    __bx_literal_class(dictionary);
}

static Ref materialize(Ref obj, Class c) {
    if (c == integer) {
        const struct literal_integer *n = obj;
        if (n->type && strchr("CSILQ", *n->type)) return __bx_unsigned_number(n->value);
        return CFNumberCreate(NULL, 4, &n->value);
    }
    if (c == real32 || c == real64)
        return CFNumberCreate(NULL, c == real32 ? 5 : 6, (const uint8_t *)obj + sizeof(Class));
    if (c == array) {
        const struct literal_array *a = obj;
        return a->count <= 1048576 ? CFArrayCreate(NULL, a->elements, a->count, kCFTypeArrayCallBacks) : NULL;
    }
    const struct literal_dict *d = obj;
    return d->count <= 1048576 ? CFDictionaryCreate(NULL, d->keys, d->values, d->count,
            kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks) : NULL;
}
Ref bx_canonical(Ref r) {
    if (!r || bx_tagged(r)) return r;
    Class c = *(Class const *)r;
    if (c && c == mutable_string) return ((NSMutableString *)r)->_content;
    if (!c || (c != integer && c != real32 && c != real64 && c != array && c != dictionary)) return r;
    static atomic_bool busy;
    static struct view { Ref original, value; struct view *next; } *views[128];
    struct view **head = views + (((uintptr_t)r >> 3) & 127);
    Ref copy = NULL;
    for (;;) {
        lock(&busy);
        for (struct view *v = *head; v; v = v->next) if (v->original == r) {
            unlock(&busy);
            CFRelease(copy);
            return v->value;
        }
        if (copy) {
            struct view *v = malloc(sizeof *v);
            if (!v) abort();
            *v = (struct view){r, copy, *head};
            *head = v;
            unlock(&busy);
            return copy;
        }
        unlock(&busy);
        copy = materialize(r, c);
        if (!copy) return NULL;
    }
}
