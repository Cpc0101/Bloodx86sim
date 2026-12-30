// NSKeyedArchiver v100000 for Foundation value graphs. Decode only the
// explicit data types below. Class names from the stream never select IMPs.
#include "objc_abi.h"
#include "cf_internal.h"
enum { DEPTH_LIMIT = 64, OBJECT_LIMIT = 65536, REF_LIMIT = 1 << 18 };

static void invalid(NSError **err, NSString *text) {
    if (err) *err = [NSError errorWithDomain:NSCocoaErrorDomain code:4864
                                    userInfo:@{NSLocalizedDescriptionKey:text}];
}
static id uid(NSUInteger index) { return objc_autorelease((id)__bx_uid(index)); }
struct encoder {
    NSMutableArray *objects;
    NSMutableDictionary *classes;
    void *seen;
    Ref path[DEPTH_LIMIT];
    unsigned left;
};
static id append(struct encoder *e, id value) {
    NSUInteger i = e->objects.count;
    if (!value || i >= OBJECT_LIMIT) return nil;
    [e->objects addObject:value];
    return uid(i);
}
static id descriptor(struct encoder *e, NSString *name) {
    id found = [e->classes objectForKey:name];
    if (!found) {
        found = append(e, @{@"$classname":name, @"$classes":@[name, @"NSObject"]});
        if (found) [e->classes setObject:found forKey:name];
    }
    return found;
}
static id encode(struct encoder *e, id obj, unsigned depth) {
    if (!e->left || depth >= DEPTH_LIMIT) return nil;
    --e->left;
    if (!obj) return uid(0);
    id previous = (id)CFDictionaryGetValue(e->seen, obj);
    if (previous) return previous;
    for (unsigned i = 0; i < depth; ++i) if (e->path[i] == obj) return nil;
    e->path[depth] = obj;
    Type type = CFGetTypeID(obj);
    id value = obj;
    if (type != STRING && type != NUMBER && type != BOOLEAN && type != DATA) {
        NSString *name = nil;
        NSMutableDictionary *body = [NSMutableDictionary dictionary];
        if (type == DATE) {
            name = @"NSDate";
            body[@"NS.time"] = [NSNumber numberWithDouble:CFDateGetAbsoluteTime(obj)];
        } else if (obj == [NSNull null]) name = @"NSNull";
        else if ([obj isKindOfClass:[NSUUID class]]) {
            name = @"NSUUID";
            uint8_t bytes[16];
            [(NSUUID *)obj getUUIDBytes:bytes];
            body[@"NS.uuidbytes"] = [NSData dataWithBytes:bytes length:16];
        } else if ([obj isKindOfClass:[NSURL class]]) {
            name = @"NSURL";
            id relative = encode(e, [(NSURL *)obj absoluteString], depth + 1);
            if (!relative) return nil;
            body[@"NS.base"] = uid(0);
            body[@"NS.relative"] = relative;
        } else if (type == ARRAY || type == DICT || [obj isKindOfClass:[NSSet class]]) {
            BOOL dict = type == DICT;
            BOOL set = !dict && type != ARRAY;
            name = dict ? @"NSDictionary" : !set ? @"NSArray" :
                   [obj isKindOfClass:[NSOrderedSet class]] ? @"NSOrderedSet" : @"NSSet";
            NSArray *array = set ? [(NSSet *)obj allObjects] : obj;
            NSMutableArray *values = [NSMutableArray array], *keys = dict ? [NSMutableArray array] : nil;
            NSUInteger n = dict ? CFDictionaryGetCount(obj) : CFArrayGetCount(array);
            if (n > e->left) return nil;
            for (NSUInteger i = 0; i < n; ++i) {
                id item;
                if (dict) {
                    id key = (id)__bx_key_at(obj, i);
                    id keyref = encode(e, key, depth + 1);
                    if (!keyref) return nil;
                    [keys addObject:keyref];
                    item = (id)CFDictionaryGetValue(obj, key);
                } else item = (id)CFArrayGetValueAtIndex(array, i);
                id reference = encode(e, item, depth + 1);
                if (!reference) return nil;
                [values addObject:reference];
            }
            body[@"NS.objects"] = values;
            if (dict) body[@"NS.keys"] = keys;
        } else return nil;
        id metadata = descriptor(e, name);
        if (!metadata) return nil;
        body[@"$class"] = metadata;
        value = body;
    }
    id result = append(e, value);
    if (result) CFDictionarySetValue(e->seen, obj, result);
    return result;
}
@implementation NSKeyedArchiver
+ (NSData *)archivedDataWithRootObject:(id)obj {
    return [self archivedDataWithRootObject:obj requiringSecureCoding:NO error:NULL];
}
+ (NSData *)archivedDataWithRootObject:(id)obj requiringSecureCoding:(BOOL)secure error:(NSError **)err {
    (void)secure; // The same allowlist applies to all archives.
    if (err) *err = nil;
    struct encoder e = {.objects = [NSMutableArray array], .classes = [NSMutableDictionary dictionary],
                        .seen = CFDictionaryCreateMutable(NULL, 0, NULL, NULL), .left = REF_LIMIT};
    [e.objects addObject:@"$null"];
    id root = e.seen ? encode(&e, obj, 0) : nil;
    CFRelease(e.seen);
    NSData *data = nil;
    if (root) {
        NSDictionary *archive = @{@"$archiver":@"NSKeyedArchiver", @"$version":@100000,
                                  @"$objects":e.objects, @"$top":@{@"root":root}};
        data = [NSPropertyListSerialization dataWithPropertyList:archive
                                       format:NSPropertyListBinaryFormat_v1_0 options:0 error:NULL];
    }
    if (!data) invalid(err, @"Invalid or unsupported object graph");
    return data;
}
@end

struct decoded { id value; bool visiting; };
struct decoder {
    NSArray *objects;
    struct decoded *cache;
    NSSet *allowed;
    NSUInteger count;
    unsigned left;
};
static bool allowed(NSSet *classes, id obj) {
    if (!classes) return YES;
    for (Class cls in classes) if ([obj isKindOfClass:cls]) return YES;
    return NO;
}
static id decode(struct decoder *, id, unsigned);
static id build(struct decoder *d, NSDictionary *body, unsigned depth) {
    uint64_t index;
    if (!__bx_uid_value(body[@"$class"], &index) || !index || index >= d->count) return nil;
    NSDictionary *meta = [d->objects objectAtIndex:index];
    if (CFGetTypeID(meta) != DICT) return nil;
    NSString *name = meta[@"$classname"];
    if (CFGetTypeID(name) != STRING) return nil;
    if ([name isEqualToString:@"NSNull"]) return [NSNull null];
    if ([name isEqualToString:@"NSDate"]) {
        NSNumber *time = body[@"NS.time"];
        return CFGetTypeID(time) == NUMBER ? [NSDate dateWithTimeIntervalSince1970:time.doubleValue + 978307200.0] : nil;
    }
    if ([name isEqualToString:@"NSUUID"]) {
        NSData *data = body[@"NS.uuidbytes"];
        if (CFGetTypeID(data) != DATA || data.length != 16) return nil;
        return [[[NSUUID alloc] initWithUUIDBytes:data.bytes] autorelease];
    }
    if ([name isEqualToString:@"NSURL"]) {
        id base = body[@"NS.base"];
        if (base && (!__bx_uid_value(base, &index) || index)) return nil;
        NSString *s = decode(d, body[@"NS.relative"], depth + 1);
        return CFGetTypeID(s) == STRING ? [NSURL URLWithString:s] : nil;
    }
    BOOL dict = [name isEqualToString:@"NSDictionary"] || [name isEqualToString:@"NSMutableDictionary"];
    BOOL array = [name isEqualToString:@"NSArray"] || [name isEqualToString:@"NSMutableArray"];
    BOOL ordered = [name isEqualToString:@"NSOrderedSet"];
    if (!dict && !array && !ordered && ![name isEqualToString:@"NSSet"]) return nil;
    NSArray *values = body[@"NS.objects"], *keys = body[@"NS.keys"];
    if (CFGetTypeID(values) != ARRAY || values.count > d->left ||
        (dict && (CFGetTypeID(keys) != ARRAY || keys.count != values.count))) return nil;
    NSMutableDictionary *map = dict ? [NSMutableDictionary dictionary] : nil;
    NSMutableArray *items = dict ? nil : [NSMutableArray array];
    for (NSUInteger i = 0, n = values.count; i < n; ++i) {
        id value = decode(d, values[i], depth + 1);
        if (!value) return nil;
        if (!dict) [items addObject:value];
        else {
            id key = decode(d, keys[i], depth + 1);
            if (!key || map[key]) return nil;
            map[key] = value;
        }
    }
    if (dict) return map;
    if (array) return items;
    return ordered ? [NSOrderedSet orderedSetWithArray:items] : [NSSet setWithArray:items];
}
static id decode(struct decoder *d, id reference, unsigned depth) {
    uint64_t index;
    if (!d->left || depth >= DEPTH_LIMIT || !__bx_uid_value(reference, &index) || !index || index >= d->count)
        return nil;
    --d->left;
    struct decoded *entry = d->cache + index;
    if (entry->visiting) return nil;
    if (entry->value) return entry->value;
    entry->visiting = true;
    id obj = [d->objects objectAtIndex:index];
    Type type = CFGetTypeID(obj);
    if (type == DICT) obj = build(d, obj, depth);
    else if (type != STRING && type != NUMBER && type != BOOLEAN && type != DATA) obj = nil;
    entry->visiting = false;
    if (obj && !allowed(d->allowed, obj)) return nil;
    entry->value = obj;
    return obj;
}
static id unarchive(NSData *data, Class rootClass, NSSet *classes, NSError **err) {
    if (err) *err = nil;
    NSDictionary *archive = [NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:NULL];
    if (CFGetTypeID(archive) != DICT || !CFEqual(archive[@"$archiver"], @"NSKeyedArchiver") ||
        !CFEqual(archive[@"$version"], @100000)) goto bad;
    NSArray *objects = archive[@"$objects"];
    NSDictionary *top = archive[@"$top"];
    if (CFGetTypeID(objects) != ARRAY || CFGetTypeID(top) != DICT ||
        !objects.count || objects.count > OBJECT_LIMIT || !CFEqual(objects[0], @"$null")) goto bad;
    id root = top[@"root"];
    uint64_t index;
    if (__bx_uid_value(root, &index) && !index) return nil;
    struct decoder d = {.objects = objects, .allowed = classes, .count = objects.count, .left = REF_LIMIT};
    d.cache = calloc(d.count, sizeof *d.cache);
    if (!d.cache) goto bad;
    id result = decode(&d, root, 0);
    free(d.cache);
    if (result && (!rootClass || [result isKindOfClass:rootClass])) return result;
bad:
    invalid(err, @"Invalid or disallowed keyed archive");
    return nil;
}
@implementation NSKeyedUnarchiver
+ (id)unarchiveObjectWithData:(NSData *)data { return unarchive(data, nil, nil, NULL); }
+ (id)unarchivedObjectOfClass:(Class)cls fromData:(NSData *)data error:(NSError **)err {
    return unarchive(data, cls, nil, err);
}
+ (id)unarchivedObjectOfClasses:(NSSet *)classes fromData:(NSData *)data error:(NSError **)err {
    return unarchive(data, nil, classes, err);
}
@end
