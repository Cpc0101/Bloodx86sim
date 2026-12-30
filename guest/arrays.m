// Both collection class clusters store elements in the CoreFoundation
// vectors. Copies own their own element list, but retain the elements.
#include "objc_abi.h"
#include "cf_internal.h"

static void check_range(NSUInteger count, NSRange r) {
    if (r.location > count || r.length > count - r.location)
        [NSException raise:@"NSRangeException" format:@"Collection range out of bounds"];
}
static void required(id obj) {
    if (!obj) [NSException raise:@"NSInvalidArgumentException" format:@"Collection cannot contain nil"];
}
static void enumerate(id self, NSFastEnumerationState *state, id *items) {
    struct vector *v = (struct vector *)bx_canonical(self);
    state->mutationsPtr = &v->mutations;
    state->itemsPtr = items;
}

@implementation NSArray
+ (instancetype)array { return [self arrayWithObjects:NULL count:0]; }
+ (instancetype)arrayWithObject:(id)obj { return [self arrayWithObjects:&obj count:1]; }
+ (instancetype)arrayWithArray:(NSArray *)array {
    if (!array) return [self array];
    return [(self == NSMutableArray.class ? [array mutableCopy] : [array copy]) autorelease];
}
+ (instancetype)arrayWithObjects:(id)first, ... {
    NSMutableArray *items = [NSMutableArray array];
    va_list args;
    va_start(args, first);
    for (id item = first; item; item = va_arg(args, id)) [items addObject:item];
    va_end(args);
    return self == NSMutableArray.class ? items : [[items copy] autorelease];
}
+ (instancetype)arrayWithObjects:(const id *)items count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; ++i) required(items[i]);
    if (self == NSMutableArray.class) {
        NSMutableArray *array = [NSMutableArray arrayWithCapacity:n];
        for (NSUInteger i = 0; i < n; ++i) CFArrayAppendValue(array, items[i]);
        return array;
    }
    return objc_autorelease((id)CFArrayCreate(NULL, (const Ref *)items, n, kCFTypeArrayCallBacks));
}
- (instancetype)init { return [self initWithArray:nil]; }
- (instancetype)initWithArray:(NSArray *)array {
    Class cls = self.class;
    [self release];
    return [[cls arrayWithArray:array] retain];
}
- (id)copyWithZone:(void *)zone { (void)zone; return (id)CFArrayCreateCopy(NULL, self); }
- (id)mutableCopyWithZone:(void *)zone { (void)zone; return CFArrayCreateMutableCopy(NULL, 0, self); }
- (NSUInteger)count { return CFArrayGetCount(self); }
- (id)firstObject { return self.count ? [self objectAtIndex:0] : nil; }
- (id)lastObject { NSUInteger n = self.count; return n ? [self objectAtIndex:n-1] : nil; }
- (id)objectAtIndex:(NSUInteger)i {
    check_range(self.count, NSMakeRange(i, 1));
    return (id)CFArrayGetValueAtIndex(self, i);
}
- (id)objectAtIndexedSubscript:(NSUInteger)i { return [self objectAtIndex:i]; }
- (NSUInteger)indexOfObjectIdenticalTo:(id)obj {
    NSUInteger n = self.count;
    for (NSUInteger i = 0; i < n; ++i) if (self[i] == obj) return i;
    return NSNotFound;
}
- (NSUInteger)indexOfObject:(id)obj {
    NSUInteger i = 0;
    for (id item in self) {
        if (item == obj || [item isEqual:obj]) return i;
        ++i;
    }
    return NSNotFound;
}
- (BOOL)containsObject:(id)obj { return [self indexOfObject:obj] != NSNotFound; }
- (BOOL)isEqualToArray:(NSArray *)other { return CFEqual(self,other); }
- (NSArray *)arrayByAddingObject:(id)obj { return [self arrayByAddingObjectsFromArray:@[obj]]; }
- (NSArray *)arrayByAddingObjectsFromArray:(NSArray *)other {
    NSMutableArray *items = [[self mutableCopy] autorelease];
    [items addObjectsFromArray:other];
    return [[items copy] autorelease];
}
- (NSArray *)subarrayWithRange:(NSRange)r {
    check_range(self.count, r);
    if (!r.length) return [NSArray array];
    const struct vector *v = bx_canonical(self);
    return [NSArray arrayWithObjects:(const id *)v->items + r.location count:r.length];
}
- (NSString *)componentsJoinedByString:(NSString *)sep {
    NSMutableString *s = [NSMutableString string];
    BOOL first = YES;
    for (id item in self) {
        if (!first) [s appendString:sep];
        [s appendString:[item description]];
        first = NO;
    }
    return [[s copy] autorelease];
}
- (void)enumerateObjectsUsingBlock:(void (^)(id, NSUInteger, BOOL *))block {
    BOOL stop = NO;
    NSUInteger i = 0;
    for (id item in self) {
        block(item, i++, &stop);
        if (stop) break;
    }
}
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)n {
    NSUInteger total = self.count, count = 0;
    enumerate(self, state, items);
    while (state->state < total && count < n)
        items[count++] = (id)CFArrayGetValueAtIndex(self, state->state++);
    return count;
}
@end

@implementation NSMutableArray
+ (instancetype)arrayWithCapacity:(NSUInteger)n {
    return objc_autorelease(CFArrayCreateMutable(NULL, n, kCFTypeArrayCallBacks));
}
- (instancetype)initWithCapacity:(NSUInteger)n {
    [self release];
    return CFArrayCreateMutable(NULL, n, kCFTypeArrayCallBacks);
}
- (void)addObject:(id)obj { required(obj); CFArrayAppendValue(self, obj); }
- (void)addObjectsFromArray:(NSArray *)array {
    NSUInteger count = array.count;
    for (NSUInteger i = 0; i < count; ++i) [self addObject:array[i]];
}
- (void)setArray:(NSArray *)array {
    if (array == self) return;
    [self removeAllObjects];
    [self addObjectsFromArray:array];
}
- (void)insertObject:(id)obj atIndex:(NSUInteger)i {
    required(obj);
    check_range(self.count, NSMakeRange(i, 0));
    CFArrayInsertValueAtIndex(self, i, obj);
}
- (void)replaceObjectAtIndex:(NSUInteger)i withObject:(id)obj {
    required(obj);
    check_range(self.count, NSMakeRange(i, 1));
    CFArraySetValueAtIndex(self, i, obj);
}
- (void)setObject:(id)obj atIndexedSubscript:(NSUInteger)i {
    required(obj);
    check_range(self.count, NSMakeRange(i, 0));
    CFArraySetValueAtIndex(self, i, obj);
}
- (void)exchangeObjectAtIndex:(NSUInteger)i withObjectAtIndex:(NSUInteger)j {
    check_range(self.count, NSMakeRange(i, 1));
    check_range(self.count, NSMakeRange(j, 1));
    CFArrayExchangeValuesAtIndices(self, i, j);
}
- (void)removeObjectAtIndex:(NSUInteger)i {
    check_range(self.count, NSMakeRange(i, 1));
    CFArrayRemoveValueAtIndex(self, i);
}
- (void)removeLastObject { if (self.count) [self removeObjectAtIndex:self.count-1]; }
- (void)removeObjectIdenticalTo:(id)obj {
    for (NSUInteger n = self.count; n; --n)
        if (self[n-1] == obj) [self removeObjectAtIndex:n-1];
}
- (void)removeObject:(id)obj {
    for (NSUInteger n = self.count; n; --n)
        if ([self[n-1] isEqual:obj]) [self removeObjectAtIndex:n-1];
}
- (void)removeObjectsInRange:(NSRange)range {
    check_range(self.count, range);
    while (range.length) [self removeObjectAtIndex:range.location + --range.length];
}
- (void)removeAllObjects { CFArrayRemoveAllValues(self); }
@end

extern Ref __bx_key_at(Ref, size_t);
@implementation NSDictionary
+ (instancetype)dictionary { return [self dictionaryWithObjects:NULL forKeys:NULL count:0]; }
+ (instancetype)dictionaryWithObject:(id)value forKey:(id)key {
    return [self dictionaryWithObjects:&value forKeys:&key count:1];
}
+ (instancetype)dictionaryWithDictionary:(NSDictionary *)dict {
    if (!dict) return [self dictionary];
    return [(self == NSMutableDictionary.class ? [dict mutableCopy] : [dict copy]) autorelease];
}
+ (instancetype)dictionaryWithObjects:(const id *)items forKeys:(const id *)keys count:(NSUInteger)n {
    for (NSUInteger i = 0; i < n; ++i) { required(keys[i]); required(items[i]); }
    NSMutableDictionary *dict = [NSMutableDictionary dictionaryWithCapacity:n];
    for (NSUInteger i = 0; i < n; ++i) [dict setObject:items[i] forKey:keys[i]];
    if (dict && self != NSMutableDictionary.class) ((struct vector *)dict)->immutable = true;
    return dict;
}
- (instancetype)init { return [self initWithDictionary:nil]; }
- (instancetype)initWithDictionary:(NSDictionary *)dict {
    Class cls = self.class;
    [self release];
    return [[cls dictionaryWithDictionary:dict] retain];
}
- (id)copyWithZone:(void *)zone { (void)zone; return (id)CFDictionaryCreateCopy(NULL, self); }
- (id)mutableCopyWithZone:(void *)zone { (void)zone; return CFDictionaryCreateMutableCopy(NULL, 0, self); }
- (NSArray *)allKeys {
    NSMutableArray *result = [NSMutableArray arrayWithCapacity:self.count];
    for (id key in self) [result addObject:key];
    return [[result copy] autorelease];
}
- (NSArray *)allValues {
    NSMutableArray *result = [NSMutableArray arrayWithCapacity:self.count];
    for (id key in self) [result addObject:self[key]];
    return [[result copy] autorelease];
}
- (BOOL)isEqualToDictionary:(NSDictionary *)dict { return CFEqual(self,dict); }
- (void)enumerateKeysAndObjectsUsingBlock:(void (^)(id, id, BOOL *))block {
    BOOL stop = NO;
    for (id key in self) {
        block(key, self[key], &stop);
        if (stop) break;
    }
}
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)n {
    NSUInteger total = self.count, count = 0;
    enumerate(self, state, items);
    while (state->state < total && count < n) items[count++] = (id)__bx_key_at(self, state->state++);
    return count;
}
- (NSUInteger)count { return CFDictionaryGetCount(self); }
- (id)objectForKey:(id)key { return (id)CFDictionaryGetValue(self, key); }
- (id)objectForKeyedSubscript:(id)key { return [self objectForKey:key]; }
@end

@implementation NSMutableDictionary
+ (instancetype)dictionaryWithCapacity:(NSUInteger)n {
    return objc_autorelease(CFDictionaryCreateMutable(NULL, n, kCFTypeDictionaryKeyCallBacks,
                                                     kCFTypeDictionaryValueCallBacks));
}
- (instancetype)initWithCapacity:(NSUInteger)n {
    [self release];
    return CFDictionaryCreateMutable(NULL, n, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
}
- (void)setObject:(id)obj forKey:(id)key {
    required(key);
    required(obj);
    id copy = [key copy];
    CFDictionarySetValue(self, copy, obj);
    [copy release];
}
- (void)setObject:(id)obj forKeyedSubscript:(id)key {
    if (obj) [self setObject:obj forKey:key];
    else [self removeObjectForKey:key];
}
- (void)removeObjectForKey:(id)key { if (key) CFDictionaryRemoveValue(self, key); }
- (void)removeAllObjects { CFDictionaryRemoveAllValues(self); }
- (void)removeObjectsForKeys:(NSArray *)keys { for (id key in keys) [self removeObjectForKey:key]; }
- (void)addEntriesFromDictionary:(NSDictionary *)other {
    if (self != other) for (id key in other) self[key] = other[key];
}
- (void)setDictionary:(NSDictionary *)other {
    if (self == other) return;
    [self removeAllObjects];
    [self addEntriesFromDictionary:other];
}
@end
