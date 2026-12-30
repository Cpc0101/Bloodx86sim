#include "objc_abi.h"
extern void uuid_generate_random(unsigned char *), uuid_unparse_upper(const unsigned char *, char *);

@implementation NSUUID
+ (instancetype)UUID { return [[[self alloc] init] autorelease]; }
- (instancetype)init {
    if ((self = [super init])) uuid_generate_random(_bytes);
    return self;
}
- (instancetype)initWithUUIDBytes:(const unsigned char *)bytes {
    if (!bytes) { [self release]; return nil; }
    if ((self = [super init])) memcpy(_bytes, bytes, 16);
    return self;
}
- (instancetype)initWithUUIDString:(NSString *)s {
    const char *text = s.UTF8String;
    if (!text || strlen(text) != 36) goto invalid;
    unsigned n = 0;
    unsigned char bytes[16] = {0};
    for (unsigned i = 0; i < 36; ++i) {
        unsigned c = (unsigned char)text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') goto invalid;
            continue;
        }
        if (c >= '0' && c <= '9') c -= '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'f') c = (c | 32) - 'a' + 10;
        else goto invalid;
        bytes[n / 2] = (bytes[n / 2] << 4) | c;
        ++n;
    }
    return [self initWithUUIDBytes:bytes];
invalid:
    [self release];
    return nil;
}
- (void)getUUIDBytes:(unsigned char *)bytes { if (bytes) memcpy(bytes, _bytes, 16); }
- (NSString *)UUIDString {
    char str[37];
    uuid_unparse_upper(_bytes, str);
    return [NSString stringWithUTF8String:str];
}
- (NSString *)description { return self.UUIDString; }
- (BOOL)isEqual:(id)other {
    return other == self || ([other isKindOfClass:[NSUUID class]] && !memcmp(_bytes, ((NSUUID *)other)->_bytes, 16));
}
@end
