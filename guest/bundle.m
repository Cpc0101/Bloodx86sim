#include "objc_abi.h"

struct image_info { const char *path; const void *base; const char *name; const void *address; };
extern int dladdr(const void *, struct image_info *);
@implementation NSBundle
+ (instancetype)mainBundle {
    static atomic_bool guard;
    static NSBundle *main;
    lock(&guard);
    if (!main) {
        Ref url = CFBundleCopyBundleURL(CFBundleGetMainBundle());
        if (url) {
            main = [self new];
            main->_path = (id)CFURLCopyFileSystemPath(url, 0);
            CFRelease(url);
        }
    }
    unlock(&guard);
    return main;
}
+ (instancetype)bundleForClass:(Class)cls {
    struct image_info image;
    if (!cls || !dladdr(cls, &image) || !image.path) return [self mainBundle];
    const char *end = image.path + strlen(image.path);
    while (end != image.path && end[-1] != '/') --end;
    if (end == image.path) return [self mainBundle];
    if (end > image.path + 1) --end;
    NSBundle *bundle = [self new];
    bundle->_path = (id)CFStringCreateWithBytes(NULL, (const uint8_t *)image.path, end - image.path, UTF8, false);
    return [bundle autorelease];
}
- (NSString *)bundlePath { return _path; }
- (NSURL *)bundleURL { return [NSURL fileURLWithPath:_path]; }

static NSDictionary *read_dictionary(NSString *path) {
    NSData *data = path ? [NSData dataWithContentsOfFile:path] : nil;
    if (!data) return nil;
    id info = [NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:NULL];
    return [info isKindOfClass:[NSDictionary class]] ? info : nil;
}

- (NSDictionary *)infoDictionary {
    static atomic_bool busy;
    lock(&busy);
    if (!_info) _info = [read_dictionary([_path stringByAppendingPathComponent:@"Info.plist"]) retain];
    unlock(&busy);
    return _info;
}
- (id)objectForInfoDictionaryKey:(NSString *)key { return key ? self.infoDictionary[key] : nil; }
- (NSString *)bundleIdentifier {
    id value = self.infoDictionary[@"CFBundleIdentifier"];
    return [value isKindOfClass:[NSString class]] ? value : nil;
}
- (NSString *)executablePath {
    id value = self.infoDictionary[@"CFBundleExecutable"];
    return [value isKindOfClass:[NSString class]] ? [_path stringByAppendingPathComponent:value] : nil;
}
- (NSURL *)executableURL {
    NSString *path = self.executablePath;
    return path ? [NSURL fileURLWithPath:path] : nil;
}
- (NSString *)resourcePath {
    NSString *folder = [_path stringByAppendingPathComponent:@"Resources"];
    BOOL directory = NO;
    return [[NSFileManager defaultManager] fileExistsAtPath:folder isDirectory:&directory] && directory ? folder : _path;
}
- (NSURL *)resourceURL { return [NSURL fileURLWithPath:self.resourcePath]; }

static BOOL component(NSString *s, BOOL subdirs) {
    const char *part = s.fileSystemRepresentation;
    if (!part || !*part) return NO;
    for (;;) {
        const char *slash = strchr(part, '/');
        size_t n = slash ? (size_t)(slash - part) : strlen(part);
        if (!n || (n == 1 && *part == '.') || (n == 2 && !strncmp(part, "..", 2))) return NO;
        if (!slash) return YES;
        if (!subdirs) return NO;
        part = slash + 1;
    }
}
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext {
    return [self pathForResource:name ofType:ext inDirectory:nil];
}
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext inDirectory:(NSString *)subdir {
    if (!component(name, YES) || (ext.length && !component(ext, NO)) ||
        (subdir.length && !component(subdir, YES))) return nil;
    NSString *path = self.resourcePath;
    if (subdir.length) path = [path stringByAppendingPathComponent:subdir];
    if (ext.length) name = [[name stringByAppendingString:@"."] stringByAppendingString:ext];
    path = [path stringByAppendingPathComponent:name];
    return [[NSFileManager defaultManager] fileExistsAtPath:path] ? path : nil;
}
- (NSURL *)URLForResource:(NSString *)name withExtension:(NSString *)ext {
    return [self URLForResource:name withExtension:ext subdirectory:nil];
}
- (NSURL *)URLForResource:(NSString *)name withExtension:(NSString *)ext subdirectory:(NSString *)subdir {
    NSString *path = [self pathForResource:name ofType:ext inDirectory:subdir];
    return path ? [NSURL fileURLWithPath:path] : nil;
}
- (NSString *)localizedStringForKey:(NSString *)key value:(NSString *)value table:(NSString *)table {
    if (!table.length) table = @"Localizable";
    NSString *file = [self pathForResource:table ofType:@"strings"];
    if (!file) file = [self pathForResource:table ofType:@"strings" inDirectory:@"Base.lproj"];
    id result = key ? read_dictionary(file)[key] : nil;
    if ([result isKindOfClass:[NSString class]]) return result;
    return value.length ? value : (key ? key : @"");
}
- (void)dealloc { [_info release]; [_path release]; [super dealloc]; }
@end
