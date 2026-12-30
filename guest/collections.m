#include "objc_abi.h"
#include "cf_internal.h"
static id autoreleased(Ref obj) { return objc_autorelease((id)obj); }

@implementation NSNumber
+ (instancetype)numberWithInteger:(NSInteger)v { return [self numberWithLong:v]; }
+ (instancetype)numberWithUnsignedInteger:(NSUInteger)v { return [self numberWithUnsignedLong:v]; }
- (NSInteger)integerValue { return (NSInteger)__bx_unsigned_value(self); }
- (NSUInteger)unsignedIntegerValue { return __bx_unsigned_value(self); }
+ (instancetype)numberWithBool:(BOOL)v { return (id)(v ? kCFBooleanTrue : kCFBooleanFalse); }
+ (instancetype)numberWithInt:(int)v { return (id)bx_small_int(v); }
+ (instancetype)numberWithUnsignedInt:(unsigned)v { return autoreleased(__bx_unsigned_number(v)); }
+ (instancetype)numberWithLong:(long)v { return autoreleased(CFNumberCreate(NULL, 4, &v)); }
+ (instancetype)numberWithUnsignedLong:(unsigned long)v { return autoreleased(__bx_unsigned_number(v)); }
+ (instancetype)numberWithLongLong:(long long)v { return autoreleased(CFNumberCreate(NULL, 4, &v)); }
+ (instancetype)numberWithUnsignedLongLong:(unsigned long long)v { return autoreleased(__bx_unsigned_number(v)); }
+ (instancetype)numberWithDouble:(double)v { return autoreleased(CFNumberCreate(NULL, 6, &v)); }
+ (instancetype)numberWithFloat:(float)v { return autoreleased(CFNumberCreate(NULL, 5, &v)); }
- (int)intValue { return (int)__bx_unsigned_value(self); }
- (long long)longLongValue { return (long long)__bx_unsigned_value(self); }
- (unsigned long long)unsignedLongLongValue { return __bx_unsigned_value(self); }
- (NSString *)stringValue { return self.description; }
- (float)floatValue { return (float)self.doubleValue; }
- (double)doubleValue { double d = 0; CFNumberGetValue(self, 6, &d); return d; }
- (BOOL)boolValue { return [self doubleValue] != 0; }
@end

extern uint64_t clock_gettime_nsec_np(int);
const NSTimeInterval NSTimeIntervalSince1970 = 978307200.0;
double CFAbsoluteTimeGetCurrent(void) {
    uint64_t t = clock_gettime_nsec_np(0);
    return ((double)(t / 1000000000) - NSTimeIntervalSince1970) + (double)(t % 1000000000) * 1e-9;
}

@implementation NSDate
+ (instancetype)date { return [self dateWithTimeIntervalSinceReferenceDate:CFAbsoluteTimeGetCurrent()]; }
+ (instancetype)now { return [self date]; }
+ (instancetype)distantFuture { return [self dateWithTimeIntervalSinceReferenceDate:63113904000.0]; }
+ (instancetype)distantPast { return [self dateWithTimeIntervalSinceReferenceDate:-63114076800.0]; }
+ (double)timeIntervalSinceReferenceDate { return CFAbsoluteTimeGetCurrent(); }
+ (instancetype)dateWithTimeIntervalSinceReferenceDate:(double)t { return autoreleased(CFDateCreate(NULL, t)); }
+ (instancetype)dateWithTimeIntervalSince1970:(double)t {
    return [self dateWithTimeIntervalSinceReferenceDate:t - NSTimeIntervalSince1970];
}
+ (instancetype)dateWithTimeIntervalSinceNow:(double)t {
    return [self dateWithTimeIntervalSinceReferenceDate:t + CFAbsoluteTimeGetCurrent()];
}
+ (instancetype)dateWithTimeInterval:(double)t sinceDate:(NSDate *)date {
    return [self dateWithTimeIntervalSinceReferenceDate:t + date.timeIntervalSinceReferenceDate];
}
- (instancetype)init { return [self initWithTimeIntervalSinceReferenceDate:CFAbsoluteTimeGetCurrent()]; }
- (instancetype)initWithTimeIntervalSinceReferenceDate:(double)t {
    [self release];
    return (id)CFDateCreate(NULL, t);
}
- (instancetype)initWithTimeIntervalSince1970:(double)t {
    return [self initWithTimeIntervalSinceReferenceDate:t - NSTimeIntervalSince1970];
}
- (instancetype)initWithTimeIntervalSinceNow:(double)t {
    return [self initWithTimeIntervalSinceReferenceDate:t + CFAbsoluteTimeGetCurrent()];
}
- (instancetype)initWithTimeInterval:(double)t sinceDate:(NSDate *)date {
    return [self initWithTimeIntervalSinceReferenceDate:t + date.timeIntervalSinceReferenceDate];
}
- (instancetype)dateByAddingTimeInterval:(double)t { return [NSDate dateWithTimeInterval:t sinceDate:self]; }
- (double)timeIntervalSinceReferenceDate { return CFDateGetAbsoluteTime(self); }
- (double)timeIntervalSince1970 { return CFDateGetAbsoluteTime(self) + NSTimeIntervalSince1970; }
- (double)timeIntervalSinceNow { return CFDateGetAbsoluteTime(self) - CFAbsoluteTimeGetCurrent(); }
- (double)timeIntervalSinceDate:(NSDate *)date { return CFDateGetAbsoluteTime(self) - date.timeIntervalSinceReferenceDate; }
- (NSComparisonResult)compare:(NSDate *)date {
    double d = [self timeIntervalSinceDate:date];
    return d < 0 ? NSOrderedAscending : d > 0 ? NSOrderedDescending : NSOrderedSame;
}
- (BOOL)isEqualToDate:(NSDate *)date { return date && [self compare:date] == NSOrderedSame; }
- (NSDate *)earlierDate:(NSDate *)date { return [self compare:date] == NSOrderedDescending ? date : self; }
- (NSDate *)laterDate:(NSDate *)date { return [self compare:date] == NSOrderedAscending ? date : self; }
@end

@implementation NSPropertyListSerialization
+ (NSData *)dataWithPropertyList:(id)plist format:(NSPropertyListFormat)format options:(NSUInteger)o error:(NSError **)err {
    if (err) *err = nil;
    return autoreleased(CFPropertyListCreateData(NULL, plist, format, o, NULL));
}
+ (id)propertyListWithData:(NSData *)data options:(NSUInteger)o format:(NSPropertyListFormat *)format error:(NSError **)err {
    if (err) *err = nil;
    return autoreleased(CFPropertyListCreateWithData(NULL, data, o, (Index *)format, NULL));
}
@end

extern size_t bx_utf8_size(Ref);
extern double strtod(const char *, char **);
@implementation NSString
- (NSInteger)integerValue { const char *s = self.UTF8String; return s ? strtol(s,NULL,10) : 0; }
- (int)intValue { return (int)self.integerValue; }
- (long long)longLongValue { return self.integerValue; }
- (double)doubleValue { const char *s = self.UTF8String; return s ? strtod(s,NULL) : 0; }
- (float)floatValue { return (float)self.doubleValue; }
- (BOOL)boolValue {
    const char *s = self.UTF8String;
    if (!s) return NO;
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) ++s;
    if (*s == 'y' || *s == 'Y' || *s == 't' || *s == 'T') return YES;
    if (*s == '+' || *s == '-') ++s;
    while (*s == '0') ++s;
    return *s >= '1' && *s <= '9';
}
+ (instancetype)string { return @""; }
+ (instancetype)stringWithString:(NSString *)text { return [[text copy] autorelease]; }
- (instancetype)init { [self release]; return @""; }
- (instancetype)initWithString:(NSString *)text { [self release]; return [text copy]; }
- (id)mutableCopyWithZone:(void *)zone { (void)zone; return [[NSMutableString alloc] initWithString:self]; }
- (instancetype)initWithData:(NSData *)data encoding:(NSStringEncoding)e {
    id result = data && e == NSUTF8StringEncoding ?
        (id)CFStringCreateWithBytes(NULL, data.bytes, data.length, UTF8, true) : nil;
    [self release];
    return result;
}
- (instancetype)initWithUTF8String:(const char *)s {
    [self release];
    return (id)CFStringCreateWithCString(NULL, s, UTF8);
}
- (unichar)characterAtIndex:(NSUInteger)i {
    if (i >= self.length) [NSException raise:@"NSRangeException" format:@"String index out of bounds"];
    return CFStringGetCharacterAtIndex(self, i);
}
- (NSRange)rangeOfComposedCharacterSequenceAtIndex:(NSUInteger)i {
    NSRange r;
    if (bx_string_cluster(self, i, &r.location, &r.length)) return r;
    [NSException raise:@"NSRangeException" format:@"String index out of bounds"];
    return NSMakeRange(NSNotFound,0);
}
- (NSRange)rangeOfString:(NSString *)text {
    const char *str = self.UTF8String, *sub = text.UTF8String;
    size_t n = bx_utf8_size(self), len = bx_utf8_size(text), units = 0;
    if (sub && str && len && len <= n) {
        for (size_t i = 0; i <= n-len; ++i) {
            unsigned c = (uint8_t)str[i];
            if ((c & 0xc0) == 0x80) continue;
            if (!memcmp(str+i, sub, len)) return NSMakeRange(units, text.length);
            units += c >= 0xf0 ? 2 : 1;
        }
    }
    return NSMakeRange(NSNotFound, 0);
}
- (BOOL)containsString:(NSString *)text { return [self rangeOfString:text].location != NSNotFound; }
static BOOL string_bounds(NSString *text, NSRange r, size_t *first, size_t *end) {
    if (r.location <= text.length && r.length <= text.length-r.location) {
        *first = bx_string_offset(text, r.location);
        *end = bx_string_offset(text, NSMaxRange(r));
        if (*first != SIZE_MAX && *end != SIZE_MAX) return YES;
    }
    [NSException raise:@"NSRangeException" format:@"Invalid string range"];
    return NO;
}
- (NSString *)substringWithRange:(NSRange)r {
    size_t from, to;
    if (!string_bounds(self, r, &from, &to)) return nil;
    return autoreleased(CFStringCreateWithBytes(NULL, (const uint8_t *)self.UTF8String + from, to-from, UTF8, false));
}
- (NSString *)substringFromIndex:(NSUInteger)i {
    return [self substringWithRange:NSMakeRange(i, i <= self.length ? self.length-i : 0)];
}
- (NSString *)substringToIndex:(NSUInteger)i { return [self substringWithRange:NSMakeRange(0, i)]; }
- (NSString *)stringByReplacingCharactersInRange:(NSRange)r withString:(NSString *)value {
    size_t from, to;
    if (!value || !string_bounds(self, r, &from, &to)) return nil;
    size_t len = bx_utf8_size(value), tail = bx_utf8_size(self)-to;
    if (from+len+tail > (16u << 20)) return nil;
    uint8_t *buf = malloc(from+len+tail+1);
    if (!buf) return nil;
    if (from) memcpy(buf, self.UTF8String, from);
    if (len) memcpy(buf+from, value.UTF8String, len);
    if (tail) memcpy(buf+from+len, self.UTF8String+to, tail);
    id result = autoreleased(CFStringCreateWithBytes(NULL, buf, from+len+tail, UTF8, false));
    free(buf);
    return result;
}
- (BOOL)hasPrefix:(NSString *)text {
    size_t n = bx_utf8_size(text);
    return text && n && n <= bx_utf8_size(self) && !memcmp(self.UTF8String, text.UTF8String, n);
}
- (BOOL)hasSuffix:(NSString *)text {
    size_t len = bx_utf8_size(self), n = bx_utf8_size(text);
    return text && n && n <= len && !memcmp(self.UTF8String + len - n, text.UTF8String, n);
}
- (NSString *)stringByAppendingString:(NSString *)s {
    size_t n = bx_utf8_size(self), m = bx_utf8_size(s);
    if (!s || n + m > (16u << 20)) return nil;
    char *data = malloc(n + m + 1);
    if (!data) return nil;
    if (n) memcpy(data, self.UTF8String, n);
    if (m) memcpy(data + n, s.UTF8String, m);
    id result = autoreleased(CFStringCreateWithBytes(NULL, (const uint8_t *)data, n + m, UTF8, false));
    free(data);
    return result;
}
+ (instancetype)stringWithUTF8String:(const char *)s { return autoreleased(CFStringCreateWithCString(NULL, s, UTF8)); }
+ (instancetype)stringWithFormat:(NSString *)format, ... {
    va_list ap;
    va_start(ap, format);
    Ref text = CFStringCreateWithFormatAndArguments(NULL, NULL, format, ap);
    va_end(ap);
    return autoreleased(text);
}
+ (instancetype)stringWithContentsOfFile:(NSString *)path encoding:(NSStringEncoding)e error:(NSError **)error {
    if (error) *error = nil;
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (!data || e != NSUTF8StringEncoding) return nil;
    return autoreleased(CFStringCreateWithBytes(NULL, data.bytes, data.length, UTF8, true));
}
- (const char *)UTF8String { return CFStringGetCStringPtr(self, UTF8); }
- (const char *)fileSystemRepresentation {
    const char *p = self.UTF8String;
    return p && strlen(p) == bx_utf8_size(self) ? p : NULL;
}
- (NSUInteger)length { return CFStringGetLength(self); }
- (BOOL)isEqualToString:(NSString *)other { return CFEqual(self, other); }
- (NSData *)dataUsingEncoding:(NSStringEncoding)e {
    if (e != NSUTF8StringEncoding) return nil;
    return [NSData dataWithBytes:self.UTF8String length:bx_utf8_size(self)];
}
- (NSArray *)componentsSeparatedByString:(NSString *)separator {
    const char *p = self.UTF8String, *sep = separator.UTF8String;
    if (!p || !sep) return nil;
    if (!*sep) return @[self];
    NSMutableArray *items = [NSMutableArray array];
    const char *next;
    while ((next = strstr(p, sep))) {
        [items addObject:autoreleased(CFStringCreateWithBytes(NULL, (const uint8_t *)p, next - p, UTF8, false))];
        p = next + strlen(sep);
    }
    [items addObject:[NSString stringWithUTF8String:p]];
    return items;
}
- (NSString *)stringByAppendingPathComponent:(NSString *)leaf {
    const char *a = self.UTF8String, *b = leaf.UTF8String;
    if (!a || !b) return nil;
    if (!*a) return leaf;
    while (*b == '/') ++b;
    return [NSString stringWithFormat:@"%s%s%s", a, a[strlen(a) - 1] == '/' ? "" : "/", b];
}
@end

@implementation NSData
- (NSString *)base64EncodedStringWithOptions:(NSUInteger)options {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = self.length, line = options & 1 ? 64 : options & 2 ? 76 : 0;
    if (n > (12u << 20)) return nil;
    const uint8_t *bytes = self.bytes;
    size_t len = ((n + 2) / 3) * 4, used = 0;
    char *encoded = malloc(len + (line ? 2 * (len / line) : 0) + 1);
    if (!encoded) return nil;
    for (size_t i = 0; i < n; i += 3) {
        if (line && i && !(i % (line / 4 * 3))) {
            if (!(options & 32) || (options & 16)) encoded[used++] = 13;
            if (!(options & 16) || (options & 32)) encoded[used++] = 10;
        }
        unsigned value = (unsigned)bytes[i] << 16;
        if (i + 1 < n) value |= (unsigned)bytes[i + 1] << 8;
        if (i + 2 < n) value |= bytes[i + 2];
        encoded[used++] = alphabet[value >> 18];
        encoded[used++] = alphabet[(value >> 12) & 63];
        encoded[used++] = i + 1 < n ? alphabet[(value >> 6) & 63] : '=';
        encoded[used++] = i + 2 < n ? alphabet[value & 63] : '=';
    }
    id result = autoreleased(CFStringCreateWithBytes(NULL, (const uint8_t *)encoded, used, UTF8, false));
    free(encoded);
    return result;
}
+ (instancetype)dataWithBytes:(const void *)bytes length:(NSUInteger)n {
    return autoreleased(CFDataCreate(NULL, bytes, n));
}
+ (instancetype)dataWithContentsOfFile:(NSString *)path {
    int fd = open(path.fileSystemRepresentation, 0);
    if (fd < 0) return nil;
    void *data = CFDataCreateMutable(NULL, 0);
    uint8_t block[8192];
    while (data) {
        long n = read(fd, block, sizeof block);
        if (!n) break;
        long before = CFDataGetLength(data);
        if (n > 0) CFDataAppendBytes(data, block, n);
        if (n < 0 || CFDataGetLength(data) != before + n) {
            CFRelease(data);
            data = NULL;
        }
    }
    close(fd);
    return autoreleased(data);
}
- (const void *)bytes { return CFDataGetBytePtr(self); }
- (NSUInteger)length { return CFDataGetLength(self); }
+ (instancetype)dataWithContentsOfURL:(NSURL *)url {
    return url.isFileURL ? [self dataWithContentsOfFile:url.path] : nil;
}
- (BOOL)writeToFile:(NSString *)path atomically:(BOOL)atomic {
    return [self writeToFile:path options:atomic ? NSDataWritingAtomic : 0 error:NULL];
}
- (BOOL)writeToURL:(NSURL *)url options:(NSUInteger)options error:(NSError **)error {
    if (!url.isFileURL) return bx_file_error(error, 22);
    return [self writeToFile:url.path options:options error:error];
}
- (BOOL)writeToFile:(NSString *)path options:(NSUInteger)options error:(NSError **)error {
    if (error) *error = nil;
    const char *name = path.fileSystemRepresentation;
    if (!name) return bx_file_error(error, 22);
    BOOL atomic = options & 1;
    unsigned protection = (options >> 28) & 15;
    if (protection > 4 || (atomic && (options & 2))) return bx_file_error(error, 22);
    if (protection) protection = protection == 1 ? 4 : protection - 1;

    char *stage = NULL;
    int fd;
    if (atomic) {
        stage = strdup([NSString stringWithFormat:@"%@.XXXXXX", path].UTF8String);
        if (!stage) return bx_file_error(error, 12);
        fd = mkstemp(stage);
    } else fd = open_dprotected_np(name, 0x601 | ((options & 2) ? 0x800 : 0), protection, 0, 0666);
    if (fd < 0) { free(stage); return bx_file_error(error, *__error()); }
    if (protection && fcntl(fd, 64, protection)) {
        int code = *__error();
        close(fd);
        if (stage) unlink(stage);
        free(stage);
        return bx_file_error(error, code);
    }
    size_t n = self.length;
    const uint8_t *p = self.bytes;
    int code = 0;
    while (n) {
        long written = write(fd, p, n);
        if (written <= 0) { code = written < 0 ? *__error() : 5; break; }
        n -= written;
        p += written;
    }
    if (close(fd) && !code) code = *__error();
    if (atomic) {
        if (!code && rename(stage, name)) code = *__error();
        if (code) unlink(stage);
        free(stage);
    }
    return code ? bx_file_error(error, code) : YES;
}
@end

extern void *__CFConstantStringClassReference[];
extern void __bx_root_callbacks(BOOL (*)(Ref, Ref), Ref (*)(Ref));
extern void __bx_cf_callbacks(const void *, Type (*)(Ref), Ref (*)(Ref), void (*)(Ref), Index (*)(Ref));
// CF reports the same public type ID for mutable and immutable values.
// The ObjC bridge additionally needs to pick the correct class cluster.
static Type bridge_type(Ref obj) {
    Type t = CFGetTypeID(obj);
    if ((t == ARRAY || t == DICT) && ((const struct vector *)bx_canonical(obj))->immutable)
        return t == ARRAY ? IMMUTABLE_ARRAY : IMMUTABLE_DICT;
    return t;
}
static Index objc_count(Ref obj) { return (Index)[(id)obj retainCount]; }
__attribute__((constructor)) static void classes(void) {
    __bx_root_callbacks(CFEqual, CFCopyDescription);
    __bx_cf_callbacks(__CFConstantStringClassReference, bridge_type, CFRetain, CFRelease, CFGetRetainCount);
    __bx_bridge_refs(objc_retain, objc_release, objc_count, __bx_weak_clear);
    __bx_bridge_class(CFStringGetTypeID(), objc_getClass("NSString"));
    __bx_bridge_class(IMMUTABLE_ARRAY, objc_getClass("NSArray"));
    __bx_bridge_class(IMMUTABLE_DICT, objc_getClass("NSDictionary"));
    __bx_bridge_class(CFArrayGetTypeID(), objc_getClass("NSMutableArray"));
    __bx_bridge_class(CFDictionaryGetTypeID(), objc_getClass("NSMutableDictionary"));
    __bx_bridge_class(CFDataGetTypeID(), objc_getClass("NSData"));
    __bx_bridge_class(CFNumberGetTypeID(), objc_getClass("NSNumber"));
    __bx_bridge_class(CFBooleanGetTypeID(), objc_getClass("NSNumber"));
    __bx_bridge_class(CFDateGetTypeID(), objc_getClass("NSDate"));
}

extern void objc_exception_throw(id) __attribute__((noreturn));
@implementation NSException
+ (void)raise:(NSString *)name format:(NSString *)format, ... {
    va_list ap;
    va_start(ap, format);
    Ref reason = CFStringCreateWithFormatAndArguments(NULL, NULL, format, ap);
    va_end(ap);
    NSException *e = [self exceptionWithName:name reason:(id)reason userInfo:nil];
    CFRelease(reason);
    [e raise];
}
+ (instancetype)exceptionWithName:(NSString *)name reason:(NSString *)reason userInfo:(NSDictionary *)info {
    NSException *e = [self new];
    e->_name = [name retain];
    e->_reason = [reason retain];
    e->_userInfo = [info retain];
    return [e autorelease];
}
- (NSString *)name { return _name; }
- (NSString *)reason { return _reason; }
- (NSDictionary *)userInfo { return _userInfo; }
- (void)raise { objc_exception_throw(self); }
- (NSString *)description { return [NSString stringWithFormat:@"%@ (%@)", _name, _reason]; }
- (void)dealloc {
    [_name release];
    [_reason release];
    [_userInfo release];
    [super dealloc];
}
@end
