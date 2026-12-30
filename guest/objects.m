#include "objc_abi.h"
#include <objc/runtime.h>

@implementation NSNull
+ (instancetype)null {
    static NSNull *shared;
    static atomic_bool busy;
    lock(&busy);
    if (!shared) shared = [self new];
    unlock(&busy);
    return shared;
}
- (NSString *)description { return @"<null>"; }
@end

@implementation NSMutableString
+ (instancetype)string { return [[[self alloc] init] autorelease]; }
+ (instancetype)stringWithString:(NSString *)s {
    NSMutableString *result = [self string];
    [result setString:s];
    return result;
}
+ (instancetype)stringWithUTF8String:(const char *)s {
    return [self stringWithString:[NSString stringWithUTF8String:s]];
}
+ (instancetype)stringWithFormat:(NSString *)format, ... {
    va_list ap;
    va_start(ap, format);
    Ref text = CFStringCreateWithFormatAndArguments(NULL, NULL, format, ap);
    va_end(ap);
    id result = [self stringWithString:(id)text];
    CFRelease(text);
    return result;
}
- (instancetype)initWithUTF8String:(const char *)s {
    return [self initWithString:[NSString stringWithUTF8String:s]];
}
- (instancetype)initWithData:(NSData *)d encoding:(NSStringEncoding)e {
    NSString *text = [[NSString alloc] initWithData:d encoding:e];
    if (!text) { [self release]; return nil; }
    [self setString:text];
    [text release];
    return self;
}
- (instancetype)init { _content = @""; return self; }
- (instancetype)initWithString:(NSString *)text { [self setString:text]; return self; }
- (void)setString:(NSString *)s {
    NSString *text = [s copy];
    [_content release];
    _content = text;
}
- (void)replaceCharactersInRange:(NSRange)r withString:(NSString *)s {
    NSString *newString = [_content stringByReplacingCharactersInRange:r withString:s];
    if (newString) [self setString:newString];
}
- (void)insertString:(NSString *)s atIndex:(NSUInteger)i {
    [self replaceCharactersInRange:NSMakeRange(i,0) withString:s];
}
- (void)deleteCharactersInRange:(NSRange)r { [self replaceCharactersInRange:r withString:@""]; }
- (void)appendString:(NSString *)s { [self setString:[_content stringByAppendingString:s]]; }
- (void)appendFormat:(NSString *)format, ... {
    va_list ap;
    va_start(ap, format);
    Ref text = CFStringCreateWithFormatAndArguments(NULL, NULL, format, ap);
    va_end(ap);
    if (text) [self appendString:(id)text];
    CFRelease(text);
}
- (id)copyWithZone:(void *)zone { (void)zone; return [_content copy]; }
- (void)dealloc { [_content release]; [super dealloc]; }
@end

@implementation NSSet
+ (instancetype)set { return [self setWithArray:[NSArray array]]; }
+ (instancetype)setWithObject:(id)obj { return [self setWithArray:@[obj]]; }
+ (instancetype)setWithArray:(NSArray *)items {
    NSSet *set = [self new];
    NSMutableArray *list = [NSMutableArray array];
    set->_items = [list retain];
    for (id obj in items) if (![set containsObject:obj]) [list addObject:obj];
    return [set autorelease];
}
- (NSUInteger)count { return _items.count; }
- (BOOL)containsObject:(id)obj {
    for (id item in _items) if (item == obj || [item isEqual:obj]) return YES;
    return NO;
}
- (NSArray *)allObjects { return _items; }
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id *)items count:(NSUInteger)n {
    return [_items countByEnumeratingWithState:state objects:items count:n];
}
- (void)dealloc { [_items release]; [super dealloc]; }
@end
@implementation NSOrderedSet
+ (instancetype)orderedSetWithArray:(NSArray *)a { return [self setWithArray:a]; }
- (id)objectAtIndex:(NSUInteger)i { return [_items objectAtIndex:i]; }
- (NSArray *)array { return _items; }
@end

@implementation NSURL
+ (instancetype)URLWithString:(NSString *)s {
    if (!s.UTF8String) return nil;
    NSURL *url = [self new];
    url->_absolute = [s copy];
    const char *path = s.UTF8String;
    const char *scheme = strstr(path, "://");
    if (scheme) path = strchr(scheme + 3, '/');
    if (!path) path = "";
    size_t n = 0;
    while (path[n] && path[n] != '?' && path[n] != '#') ++n;
    char *bytes = malloc(n + 1);
    if (!bytes) { [url release]; return nil; }
    size_t used = 0;
    for (size_t i = 0; i < n; ++i) {
        if (path[i] != '%') { bytes[used++] = path[i]; continue; }
        if (n - i < 3) goto invalid;
        unsigned v = 0;
        for (int j = 0; j < 2; ++j) {
            unsigned ch = (unsigned char)path[++i];
            if (ch >= '0' && ch <= '9') ch -= '0';
            else if ((ch | 32) >= 'a' && (ch | 32) <= 'f') ch = (ch | 32) - 'a' + 10;
            else goto invalid;
            v = (v << 4) | ch;
        }
        if (!v) goto invalid;
        bytes[used++] = v;
    }
    url->_path = (id)CFStringCreateWithBytes(NULL, (const uint8_t *)bytes, used, UTF8, false);
    if (!url->_path) goto invalid;
    free(bytes);
    return [url autorelease];
invalid:
    free(bytes);
    [url release];
    return nil;
}
+ (instancetype)fileURLWithPath:(NSString *)s {
    const unsigned char *path = (const unsigned char *)s.UTF8String;
    if (!path) return nil;
    size_t n = strlen((const char *)path);
    char *text = malloc(3 * n + 9);
    if (!text) return nil;
    memcpy(text, "file:///", 8);
    size_t j = *path == '/' ? 7 : 8;
    const char *hex = "0123456789ABCDEF";
    for (size_t i = 0; i < n; ++i) {
        unsigned c = path[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || strchr("/-._~", c)) text[j++] = c;
        else { text[j++] = '%'; text[j++] = hex[c >> 4]; text[j++] = hex[c & 15]; }
    }
    text[j] = 0;
    id result = [self URLWithString:[NSString stringWithUTF8String:text]];
    free(text);
    return result;
}
- (BOOL)isFileURL { return [_absolute hasPrefix:@"file:"]; }
- (NSString *)path { return _path; }
- (NSString *)absoluteString { return _absolute; }
- (NSString *)description { return _absolute; }
- (void)dealloc { [_absolute release]; [_path release]; [super dealloc]; }
@end

@implementation NSProxy
+ (BOOL)instancesRespondToSelector:(SEL)sel { return class_respondsToSelector(self, sel); }
@end

NSString *const NSCocoaErrorDomain = @"NSCocoaErrorDomain";
NSString *const NSPOSIXErrorDomain = @"NSPOSIXErrorDomain";
NSString *const NSLocalizedDescriptionKey = @"NSLocalizedDescription";
@implementation NSError
+ (instancetype)errorWithDomain:(NSString *)domain code:(NSInteger)code userInfo:(NSDictionary *)info {
    NSError *error = [self new];
    error->_code = code;
    error->_domain = [domain copy];
    error->_info = [info retain];
    return [error autorelease];
}
- (NSString *)domain { return _domain; }
- (NSInteger)code { return _code; }
- (NSDictionary *)userInfo { return _info; }
- (NSString *)localizedDescription {
    return _info[NSLocalizedDescriptionKey] ?: [NSString stringWithFormat:@"%@ (%ld)", _domain, _code];
}
- (NSString *)description { return [self localizedDescription]; }
- (void)dealloc { [_domain release]; [_info release]; [super dealloc]; }
@end
