// Registered defaults stay local to the process. With a selected app
// container only the stored domains are serialized, inside guest memory.
#include "objc_abi.h"
#include "cf_internal.h"
static atomic_bool guard;
static NSMutableDictionary *suites, *registered;
static BOOL persistent, dirty;
extern int mkdir(const char *, unsigned);
static NSString *const preferences = @"/var/mobile/Library/Preferences/UserDefaults.plist";

// Called under guard, once for all suites. The suite name is a plist key,
// never a path component. Keep the nested property-list values immutable.
static void load_domains(void) {
    if (suites) return;
    suites = [NSMutableDictionary new];
    if (!getenv("BX_APP_STORE")) return;
    persistent = YES;
    @autoreleasepool {
        NSData *data = [NSData dataWithContentsOfFile:preferences];
        NSDictionary *saved = data ? [NSPropertyListSerialization propertyListWithData:data
                                       options:0 format:NULL error:NULL] : nil;
        if (saved && CFGetTypeID(saved) == DICT) {
            for (NSString *name in saved) {
                NSDictionary *domain = saved[name];
                if (CFGetTypeID(name) != STRING || CFGetTypeID(domain) != DICT) continue;
                suites[name] = [[domain mutableCopy] autorelease];
            }
        }
    }
}

static BOOL flush_domains(void) {
    if (!persistent || !dirty) return YES;
    @autoreleasepool {
        mkdir("/var/mobile/Library/Preferences", 0700);
        NSData *data = [NSPropertyListSerialization dataWithPropertyList:suites
                       format:NSPropertyListBinaryFormat_v1_0 options:0 error:NULL];
        dirty = !data || ![data writeToFile:preferences atomically:YES];
    }
    return !dirty;
}

static id snapshot(id obj, unsigned depth, unsigned *budget) {
    if (!obj || !*budget || depth > 48) return nil;
    --*budget;
    switch (CFGetTypeID(obj)) {
    case STRING: return [[obj copy] autorelease];
    case BOOLEAN: case NUMBER: case DATE: return obj;
    case DATA: return [NSData dataWithBytes:[obj bytes] length:[obj length]];
    case ARRAY: {
        NSMutableArray *result = [NSMutableArray array];
        for (id item in (NSArray *)obj) {
            id value = snapshot(item, depth+1, budget);
            if (!value) return nil;
            [result addObject:value];
        }
        return [[result copy] autorelease];
    }
    case DICT: {
        NSMutableDictionary *result = [NSMutableDictionary dictionary];
        for (id key in (NSDictionary *)obj) {
            if (CFGetTypeID(key) != STRING) return nil;
            id value = snapshot([obj objectForKey:key], depth+1, budget);
            if (!value) return nil;
            result[key] = value;
        }
        return [[result copy] autorelease];
    }
    default: return nil;
    }
}
static id property_list(id obj) {
    unsigned budget = 65536;
    id value = snapshot(obj, 0, &budget);
    if (!value) [NSException raise:@"NSInvalidArgumentException" format:@"Expected property list value"];
    return value;
}
static NSMutableDictionary *domain(NSMutableDictionary **all, NSString *name) {
    if (!*all) *all = [NSMutableDictionary new];
    NSMutableDictionary *dict = (*all)[name];
    if (!dict) (*all)[name] = dict = [NSMutableDictionary dictionary];
    return dict;
}

@implementation NSUserDefaults
+ (instancetype)standardUserDefaults {
    static atomic_bool busy;
    static NSUserDefaults *standard;
    lock(&busy);
    if (!standard) standard = [[self alloc] initWithSuiteName:nil];
    unlock(&busy);
    return standard;
}
- (instancetype)init { return [self initWithSuiteName:nil]; }
- (instancetype)initWithSuiteName:(NSString *)name {
    if (!(self = [super init])) return nil;
    NSString *suite = name ? [[name copy] autorelease] : @"NSGlobalDomain";
    lock(&guard);
    load_domains();
    _values = domain(&suites, suite);
    _fallback = domain(&registered, suite);
    unlock(&guard);
    return self;
}
- (void)setObject:(id)value forKey:(NSString *)key {
    if (!key) return;
    id copy = value ? property_list(value) : nil;
    NSString *name = [[key copy] autorelease];
    lock(&guard);
    _values[name] = copy;
    if (persistent) { dirty = YES; flush_domains(); }
    unlock(&guard);
}
- (BOOL)synchronize {
    lock(&guard);
    BOOL saved = flush_domains();
    unlock(&guard);
    return saved;
}
- (void)removeObjectForKey:(NSString *)key { [self setObject:nil forKey:key]; }
- (void)registerDefaults:(NSDictionary *)defaults {
    if (!defaults) return;
    NSDictionary *values = property_list(defaults);
    lock(&guard);
    [_fallback addEntriesFromDictionary:values];
    unlock(&guard);
}
- (id)objectForKey:(NSString *)key {
    if (!key) return nil;
    lock(&guard);
    id result = [(_values[key] ?: _fallback[key]) retain];
    unlock(&guard);
    return [result autorelease];
}
- (NSDictionary *)dictionaryRepresentation {
    lock(&guard);
    NSMutableDictionary *merged = [_fallback mutableCopy];
    [merged addEntriesFromDictionary:_values];
    unlock(&guard);
    NSDictionary *result = [merged copy];
    [merged release];
    return [result autorelease];
}
- (void)setInteger:(NSInteger)value forKey:(NSString *)key { [self setObject:@(value) forKey:key]; }
- (void)setBool:(BOOL)value forKey:(NSString *)key { [self setObject:@(value) forKey:key]; }
- (void)setDouble:(double)value forKey:(NSString *)key { [self setObject:@(value) forKey:key]; }
- (void)setFloat:(float)value forKey:(NSString *)key { [self setObject:@(value) forKey:key]; }
- (id)bx_numeric:(NSString *)key {
    id obj = [self objectForKey:key];
    return [obj isKindOfClass:NSString.class] || [obj isKindOfClass:NSNumber.class] ? obj : nil;
}
- (NSInteger)integerForKey:(NSString *)key { return [[self bx_numeric:key] integerValue]; }
- (BOOL)boolForKey:(NSString *)key { return [[self bx_numeric:key] boolValue]; }
- (double)doubleForKey:(NSString *)key { return [[self bx_numeric:key] doubleValue]; }
- (float)floatForKey:(NSString *)key { return [[self bx_numeric:key] floatValue]; }
- (NSString *)stringForKey:(NSString *)key {
    id obj = [self bx_numeric:key];
    return [obj isKindOfClass:NSString.class] ? obj : [obj stringValue];
}
- (NSArray *)arrayForKey:(NSString *)key {
    id item = [self objectForKey:key];
    return CFGetTypeID(item) == ARRAY ? item : nil;
}
- (NSArray *)stringArrayForKey:(NSString *)key {
    NSArray *items = [self arrayForKey:key];
    for (id item in items) if (CFGetTypeID(item) != STRING) return nil;
    return items;
}
- (NSDictionary *)dictionaryForKey:(NSString *)key {
    id item = [self objectForKey:key];
    return CFGetTypeID(item) == DICT ? item : nil;
}
- (NSData *)dataForKey:(NSString *)key {
    id item = [self objectForKey:key];
    return CFGetTypeID(item) == DATA ? item : nil;
}
@end
