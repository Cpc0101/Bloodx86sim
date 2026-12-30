#include "objc_abi.h"
#include <objc/runtime.h>
static const char *unqualified(const char *type) {
    while (*type && strchr("rnNoORV", *type)) ++type;
    return type;
}
// Skip one complete ObjC type, including block/object qualifiers, pointers
// and nested aggregate encodings. Offsets belong to the signature, not the type.
static const char *type_end(const char *p) {
    p = unqualified(p);
    while (*p == '^') p = unqualified(p + 1);
    if (!*p) return NULL;
    if (*p == '@' && p[1] == '?') return p + 2;
    if (*p == '@' && p[1] == '"') {
        const char *end = strchr(p + 2, '"');
        return end ? end + 1 : NULL;
    }
    if (strchr("[{(", *p)) {
        unsigned depth = 1;
        while (*++p) {
            if (strchr("[{(", *p)) ++depth;
            if (strchr("]})", *p) && !--depth) return p + 1;
        }
        return NULL;
    }
    return p + 1;
}
@implementation NSMethodSignature
+ (instancetype)signatureWithObjCTypes:(const char *)types {
    if (!types || !*types || strlen(types) > 16384) return nil;
    NSMethodSignature *sig = [self new];
    size_t cap = strlen(types);
    sig->_args = calloc(cap + 1, sizeof *sig->_args);
    sig->_types = malloc(cap * 2 + 1);
    if (!sig->_args || !sig->_types) goto bad;
    char *dst = sig->_types;
    unsigned count = 0;
    while (*types) {
        const char *end = type_end(types);
        if (!end || end <= types) goto bad;
        sig->_args[count++] = dst;
        memcpy(dst, types, end - types);
        dst += end - types;
        *dst++ = 0;
        types = end;
        if (*types == '+' || *types == '-') ++types;
        while (*types >= '0' && *types <= '9') {
            if (count == 1) sig->_length = sig->_length * 10 + *types - '0';
            ++types;
        }
    }
    sig->_count = count - 1;
    return [sig autorelease];
bad:
    [sig release];
    return nil;
}
- (const char *)methodReturnType { return _types; }
- (const char *)getArgumentTypeAtIndex:(NSUInteger)n { return n < _count ? _args[n + 1] : NULL; }
- (NSUInteger)numberOfArguments { return _count; }
- (NSUInteger)frameLength { return _length; }
- (void)dealloc { free(_types); free(_args); [super dealloc]; }
@end

static id get_value(id obj, SEL sel, Method method, Ivar ivar) {
    const char *type = ivar ? ivar_getTypeEncoding(ivar) : method_getTypeEncoding(method);
    if (!type) return nil;
    const char *data = ivar ? (const char *)obj + ivar_getOffset(ivar) : NULL;
    IMP fn = method_getImplementation(method);
#define GET(T) (data ? *(T const *)data : ((T (*)(id, SEL))fn)(obj, sel))
    switch (*unqualified(type)) {
    case '@': case '#': return GET(id);
    case 'B': return [NSNumber numberWithBool:GET(BOOL)];
    case 'c': return [NSNumber numberWithInt:GET(signed char)];
    case 'C': return [NSNumber numberWithUnsignedInt:GET(unsigned char)];
    case 's': return [NSNumber numberWithInt:GET(short)];
    case 'S': return [NSNumber numberWithUnsignedInt:GET(unsigned short)];
    case 'i': case 'l': return [NSNumber numberWithInt:GET(int)];
    case 'I': case 'L': return [NSNumber numberWithUnsignedInt:GET(unsigned)];
    case 'q': return [NSNumber numberWithLongLong:GET(long long)];
    case 'Q': return [NSNumber numberWithUnsignedLongLong:GET(unsigned long long)];
    case 'f': return [NSNumber numberWithFloat:GET(float)];
    case 'd': return [NSNumber numberWithDouble:GET(double)];
    default: return nil;
    }
#undef GET
}
@implementation NSObject (NSKeyValueCoding)
+ (BOOL)accessInstanceVariablesDirectly { return YES; }
- (id)valueForKey:(NSString *)key {
    if ([self isKindOfClass:objc_getClass("NSDictionary")]) return [(NSDictionary *)self objectForKey:key];
    const char *name = key.UTF8String;
    if (!name || !*name || strlen(name) > 1024 || strchr(name, ':')) return [self valueForUndefinedKey:key];
    char storage[1030];
    char *cap = storage + 3;
    memcpy(cap, name, strlen(name) + 1);
    if (*cap >= 'a' && *cap <= 'z') *cap -= 32;
    Class cls = object_getClass(self);
    const char *prefixes[] = {"get", "", "is", "_"};
    for (unsigned i = 0; i < 4; ++i) {
        size_t len = strlen(prefixes[i]);
        memcpy(cap - len, prefixes[i], len);
        if (i == 3) *cap = *name;
        SEL sel = sel_registerName(i == 1 ? name : cap - len);
        Method method = class_getInstanceMethod(cls, sel);
        if (method) return get_value(self, sel, method, NULL);
    }
    if ([cls accessInstanceVariablesDirectly]) {
        *cap = *name;
        cap[-1] = '_';
        Ivar var = class_getInstanceVariable(cls, cap - 1);
        if (!var) {
            if (*cap >= 'a' && *cap <= 'z') *cap -= 32;
            memcpy(storage, "_is", 3);
            var = class_getInstanceVariable(cls, storage);
        }
        if (!var) var = class_getInstanceVariable(cls, name);
        if (!var) var = class_getInstanceVariable(cls, storage + 1);
        if (var) return get_value(self, NULL, NULL, var);
    }
    return [self valueForUndefinedKey:key];
}
- (id)valueForKeyPath:(NSString *)path {
    id result = self;
    for (NSString *key in [path componentsSeparatedByString:@"."]) result = [result valueForKey:key];
    return result;
}
- (id)valueForUndefinedKey:(NSString *)key {
    [NSException raise:@"NSUnknownKeyException" format:@"Undefined key %@", key];
    return nil;
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector {
    Method method = class_getInstanceMethod(object_getClass(self), selector);
    return [NSMethodSignature signatureWithObjCTypes:method_getTypeEncoding(method)];
}
@end
