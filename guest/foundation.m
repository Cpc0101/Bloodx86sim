#include "objc_abi.h"
NSString *NSStringFromClass(Class c) { return c ? [NSString stringWithUTF8String:class_getName(c)] : nil; }
NSString *NSStringFromSelector(SEL s) { return s ? [NSString stringWithUTF8String:sel_getName(s)] : nil; }
Class NSClassFromString(NSString *s) { return objc_getClass(s.UTF8String); }
SEL NSSelectorFromString(NSString *s) { return sel_registerName(s.UTF8String); }
void NSLog(NSString *format, ...) {
    va_list ap;
    va_start(ap, format);
    Ref text = CFStringCreateWithFormatAndArguments(NULL, NULL, format, ap);
    va_end(ap);
    const char *msg = CFStringGetCStringPtr(text, UTF8);
    if (msg) { write(2, msg, strlen(msg)); write(2, "\n", 1); }
    CFRelease(text);
}


NSString *NSHomeDirectory(void) {
    const char *home = getenv("HOME");
    return [NSString stringWithUTF8String:home ? home : "/var/mobile"];
}
NSString *NSTemporaryDirectory(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) return @"/tmp/";
    return [NSString stringWithFormat:@"%s%s", tmp, tmp[strlen(tmp) - 1] == '/' ? "" : "/"];
}

extern int mkdir(const char *, unsigned), rmdir(const char *), stat(const char *, void *);
NSString *const NSFileSize = @"NSFileSize";
NSString *const NSFileType = @"NSFileType";
NSString *const NSFileTypeDirectory = @"NSFileTypeDirectory";
NSString *const NSFileTypeRegular = @"NSFileTypeRegular";
NSString *const NSFilePosixPermissions = @"NSFilePosixPermissions";
NSString *const NSFileProtectionNone = @"NSFileProtectionNone";
NSString *const NSFileProtectionCompleteUnlessOpen = @"NSFileProtectionCompleteUnlessOpen";
NSString *const NSFileProtectionCompleteUntilFirstUserAuthentication = @"NSFileProtectionCompleteUntilFirstUserAuthentication";
NSString *const NSFileProtectionKey = @"NSFileProtectionKey";
NSString *const NSFileProtectionComplete = @"NSFileProtectionComplete";
static NSString *protection_name(unsigned cls) {
    switch (cls) {
    case 1: return NSFileProtectionComplete;
    case 2: return NSFileProtectionCompleteUnlessOpen;
    case 3: return NSFileProtectionCompleteUntilFirstUserAuthentication;
    default: return NSFileProtectionNone;
    }
}
static BOOL remove_item(NSFileManager *mgr, NSString *path, NSError **error, unsigned depth) {
    const char *name = path.fileSystemRepresentation;
    if (!name || !*name || depth > 64) return bx_file_error(error, 22);
    if (!unlink(name)) return YES;
    if (*__error() != 1) return bx_file_error(error, *__error());
    if (!rmdir(name)) return YES;
    if (*__error() != 66) return bx_file_error(error, *__error());
    NSArray *children = [mgr contentsOfDirectoryAtPath:path error:error];
    if (!children) return NO;
    for (NSString *item in children)
        if (!remove_item(mgr, [path stringByAppendingPathComponent:item], error, depth + 1)) return NO;
    return !rmdir(name) || bx_file_error(error, *__error());
}
@implementation NSFileManager
+ (instancetype)defaultManager {
    static atomic_bool guard;
    static NSFileManager *instance;
    lock(&guard);
    if (!instance) instance = [self new];
    unlock(&guard);
    return instance;
}
- (BOOL)fileExistsAtPath:(NSString *)path { return [self fileExistsAtPath:path isDirectory:NULL]; }
- (BOOL)fileExistsAtPath:(NSString *)path isDirectory:(BOOL *)directory {
    uint8_t info[144];
    const char *name = path.fileSystemRepresentation;
    if (!name || stat(name, info)) return NO;
    if (directory) *directory = (info[5] & 0xf0) == 0x40;
    return YES;
}
- (NSDictionary *)attributesOfItemAtPath:(NSString *)path error:(NSError **)error {
    if (error) *error = nil;
    uint8_t info[144];
    const char *name = path.fileSystemRepresentation;
    if (!name || stat(name, info)) { bx_file_error(error, name ? *__error() : 22); return nil; }
    uint16_t mode;
    uint64_t size;
    memcpy(&mode, info + 4, 2);
    memcpy(&size, info + 96, 8);
    BOOL dir = (mode & 0170000) == 0040000;
    NSMutableDictionary *attrs = [NSMutableDictionary dictionary];
    attrs[NSFileType] = dir ? NSFileTypeDirectory : NSFileTypeRegular;
    attrs[NSFilePosixPermissions] = [NSNumber numberWithInt:mode & 07777];
    attrs[NSFileSize] = [NSNumber numberWithUnsignedLongLong:size];
    if (!dir) {
        int fd = open(name, 0);
        if (fd >= 0) {
            int cls = fcntl(fd, 63);
            if (cls >= 0) attrs[NSFileProtectionKey] = protection_name(cls);
            close(fd);
        }
    }
    return attrs;
}
- (BOOL)createDirectoryAtPath:(NSString *)path withIntermediateDirectories:(BOOL)parents
                   attributes:(NSDictionary *)attrs error:(NSError **)error {
    if (error) *error = nil;
    const char *name = path.fileSystemRepresentation;
    if (!name || !*name) return bx_file_error(error, 22);
    unsigned mode = attrs[NSFilePosixPermissions] ? [attrs[NSFilePosixPermissions] intValue] : 0777;
    if (!parents) return !mkdir(name, mode) || bx_file_error(error, *__error());
    NSString *dir = *name == '/' ? @"/" : @"";
    for (NSString *part in [path componentsSeparatedByString:@"/"]) {
        if (!part.length || [part isEqualToString:@"."]) continue;
        if ([part isEqualToString:@".."]) return bx_file_error(error, 22);
        dir = [dir stringByAppendingPathComponent:part];
        BOOL isdir = NO;
        if ([self fileExistsAtPath:dir isDirectory:&isdir]) {
            if (!isdir) return bx_file_error(error, 20);
        } else if (mkdir(dir.fileSystemRepresentation, mode)) return bx_file_error(error, *__error());
    }
    return YES;
}
- (NSArray *)contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error {
    if (error) *error = nil;
    int fd = open(path.fileSystemRepresentation, 0x100000);
    if (fd < 0) { bx_file_error(error, *__error()); return nil; }
    NSMutableArray *objects = [NSMutableArray array];
    long cookie = 0;
    uint8_t entries[4096];
    for (;;) {
        int size = getdirentries64(fd, entries, sizeof entries, &cookie);
        if (size <= 0) { if (size < 0) { bx_file_error(error, *__error()); objects = nil; } break; }
        int offset = 0;
        while (offset < size) {
            uint16_t bytes;
            if (size - offset < 22) goto malformed;
            memcpy(&bytes, entries + offset + 16, 2);
            if (bytes < 22 || bytes > size - offset) goto malformed;
            const char *name = (const char *)entries + offset + 21;
            if (!memchr(name, 0, bytes - 21)) goto malformed;
            if (strcmp(name, ".") && strcmp(name, ".."))
                [objects addObject:[NSString stringWithUTF8String:name]];
            offset += bytes;
        }
    }
    close(fd);
    return objects;
malformed:
    bx_file_error(error, 5);
    close(fd);
    return nil;
}
- (BOOL)createFileAtPath:(NSString *)path contents:(NSData *)data attributes:(NSDictionary *)attrs {
    NSUInteger options = 0;
    id protection = attrs[NSFileProtectionKey];
    if (protection) {
        for (unsigned cls = 1; cls <= 4; ++cls)
            if ([protection isEqual:protection_name(cls)]) options = (cls == 4 ? 1u : cls + 1) << 28;
        if (!options) return NO;
    }
    if (!data) data = [NSData dataWithBytes:NULL length:0];
    return [data writeToFile:path options:options error:NULL];
}
- (BOOL)removeItemAtPath:(NSString *)path error:(NSError **)error {
    if (error) *error = nil;
    return remove_item(self, path, error, 0);
}
@end
