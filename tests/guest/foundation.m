#include "guest.h"
#include <Foundation/Foundation.h>
#include <objc/runtime.h>
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
@protocol Numeric
- (NSInteger)priority;
@end
@protocol Message <Numeric>
- (NSString *)message;
@optional
+ (BOOL)ready;
@end
@interface Note : NSObject <Message> { NSString *_subject; }
@property(nonatomic, copy) NSString *title;
@end
@implementation Note
- (instancetype)init { if ((self = [super init])) _subject = @"report"; return self; }
- (NSInteger)priority { return -53; }
- (NSString *)message { return _title; }
- (void)dealloc { [_title release]; [super dealloc]; }
@end

static int reflection(void) {
    Note *item = [Note new];
    NSMutableString *title = [NSMutableString stringWithString:@"guest"];
    [title appendFormat:@"-%d", 3];
    item.title = title;
    [title appendString:@"!"];
    CHECK([item.title isEqualToString:@"guest-3"] && [title isEqualToString:@"guest-3!"]);
    CHECK([item conformsToProtocol:@protocol(Numeric)] && [item conformsToProtocol:@protocol(Message)]);
    CHECK(protocol_isEqual(@protocol(Numeric), objc_getProtocol("Numeric")));
    CHECK(protocol_conformsToProtocol(@protocol(Message), @protocol(Numeric)));
    unsigned count;
    Protocol **protocols = protocol_copyProtocolList(@protocol(Message), &count);
    CHECK(count == 1 && protocols && protocol_isEqual(protocols[0], @protocol(Numeric)));
    free(protocols);
    struct objc_method_description desc = protocol_getMethodDescription(@protocol(Message), @selector(message), YES, YES);
    CHECK(desc.types && *desc.types == '@' && sel_isEqual(desc.name, @selector(message)));
    desc = protocol_getMethodDescription(@protocol(Message), @selector(ready), NO, NO);
    CHECK(desc.types && *desc.types == 'B');
    NSMethodSignature *sig = [item methodSignatureForSelector:@selector(setTitle:)];
    CHECK(sig.numberOfArguments == 3 && sig.frameLength && *sig.methodReturnType == 'v');
    CHECK(!strcmp([sig getArgumentTypeAtIndex:2], "@"));
    Ivar field = class_getInstanceVariable([Note class], "_subject");
    CHECK(field && [object_getIvar(item, field) isEqualToString:@"report"]);
    CHECK([[item valueForKey:@"subject"] isEqualToString:@"report"]);
    CHECK([[item valueForKey:@"priority"] intValue] == -53);
    CHECK([[item valueForKeyPath:@"title.length"] intValue] == 7);
    CHECK(class_getProperty([Note class], "title"));
    BOOL caught = NO;
    @try { (void)[item valueForKey:@"missing"]; }
    @catch (NSException *e) { caught = [e.name isEqualToString:@"NSUnknownKeyException"]; }
    CHECK(caught);
    [item release];
    return 0;
}

static int files(void) {
    NSFileManager *m = [NSFileManager defaultManager];
    NSError *error = nil;
    NSString *base = @"/tmp/guest apps", *sub = @"/tmp/guest apps/notes";
    CHECK([m createDirectoryAtPath:sub withIntermediateDirectories:YES attributes:nil error:&error] && !error);
    BOOL dir = NO;
    CHECK([m fileExistsAtPath:sub isDirectory:&dir] && dir);
    NSArray *classes = @[NSFileProtectionNone, NSFileProtectionComplete, NSFileProtectionCompleteUnlessOpen,
                         NSFileProtectionCompleteUntilFirstUserAuthentication];
    NSString *entry = [sub stringByAppendingPathComponent:@"笔记 #1"];
    NSURL *url = [NSURL fileURLWithPath:entry];
    CHECK([url.path isEqualToString:entry] && url.isFileURL && [url.absoluteString containsString:@"%23"]);
    NSData *data = [@"abc?" dataUsingEncoding:NSUTF8StringEncoding];
    CHECK([[data base64EncodedStringWithOptions:0] isEqualToString:@"YWJjPw=="]);
    CHECK([[m attributesOfItemAtPath:sub error:&error][NSFileType] isEqualToString:NSFileTypeDirectory]);
    for (unsigned i = 0; i < 4; ++i) {
        NSUInteger options = ((i + 1) << 28) | NSDataWritingAtomic;
        CHECK([data writeToURL:url options:options error:&error] && !error);
        NSDictionary *attrs = [m attributesOfItemAtPath:entry error:&error];
        CHECK([attrs[NSFileProtectionKey] isEqual:classes[i]] && [attrs[NSFileSize] intValue] == 4);
        CHECK([m createFileAtPath:entry contents:data attributes:@{NSFileProtectionKey:classes[3-i]}]);
        attrs = [m attributesOfItemAtPath:entry error:&error];
        CHECK([attrs[NSFileProtectionKey] isEqual:classes[3-i]]);
    }
    CHECK([[NSData dataWithContentsOfURL:url] isEqual:data]);
    CHECK(![data writeToFile:entry options:NSDataWritingWithoutOverwriting error:&error] && error.code == 17);
    CHECK([m contentsOfDirectoryAtPath:sub error:&error].count == 1 && !error);
    CHECK([m removeItemAtPath:base error:&error] && ![m fileExistsAtPath:entry]);
    CHECK(![m contentsOfDirectoryAtPath:base error:&error] && error.code == 2);
    return 0;
}

static int archive(void) {
    NSUUID *uuid = [NSUUID UUID];
    CHECK(uuid && ![[NSUUID alloc] initWithUUIDString:@"bad"]);
    NSUUID *decoded = [[NSUUID alloc] initWithUUIDString:uuid.UUIDString];
    CHECK([decoded isEqual:uuid]);
    [decoded release];
    NSArray *list = @[[NSDate dateWithTimeIntervalSince1970:42], uuid, [NSURL fileURLWithPath:@"/tmp/q"]];
    NSData *data = [NSKeyedArchiver archivedDataWithRootObject:@[list, list] requiringSecureCoding:YES error:NULL];
    CHECK(data && data.length);
    NSError *error = nil;
    NSArray *back = [NSKeyedUnarchiver unarchivedObjectOfClass:[NSArray class] fromData:data error:&error];
    CHECK(!error && back.count == 2 && back[0] == back[1] && [back[0][1] isEqual:uuid]);
    CHECK([back[0][0] timeIntervalSince1970] == 42 && [[back[0][2] path] isEqualToString:@"/tmp/q"]);
    CHECK(![NSKeyedUnarchiver unarchivedObjectOfClass:[NSString class] fromData:data error:&error] && error);
    NSSet *classes = [NSSet setWithObject:[NSArray class]];
    CHECK(![NSKeyedUnarchiver unarchivedObjectOfClasses:classes fromData:data error:&error] && error);
    CHECK(![NSJSONSerialization isValidJSONObject:list]);
    return 0;
}
static int string_ranges(void) {
    NSString *s = @"A🌱中文";
    CHECK(NSEqualRanges([@"Aé" rangeOfComposedCharacterSequenceAtIndex:2],NSMakeRange(1,2)));
    CHECK(NSEqualRanges([@"x👩🏽‍💻" rangeOfComposedCharacterSequenceAtIndex:3],NSMakeRange(1,7)));
    CHECK(NSEqualRanges([@"🇫🇷🇨🇳" rangeOfComposedCharacterSequenceAtIndex:5],NSMakeRange(4,4)));
    CHECK(s.length == 5 && [s characterAtIndex:0] == 'A');
    CHECK([s characterAtIndex:1] == 0xd83c && [s characterAtIndex:2] == 0xdf31);
    CHECK(NSEqualRanges([s rangeOfString:@"中文"],NSMakeRange(3,2)));
    CHECK([s rangeOfString:@"not found"].location == NSNotFound);
    CHECK([[s substringFromIndex:3] isEqualToString:@"中文"]);
    CHECK([[s substringToIndex:3] isEqualToString:@"A🌱"]);
    NSMutableString *edit = [NSMutableString stringWithString:s];
    [edit deleteCharactersInRange:NSMakeRange(1,2)];
    [edit insertString:@"B" atIndex:1];
    CHECK([edit isEqualToString:@"AB中文"]);
    [edit replaceCharactersInRange:NSMakeRange(2,1) withString:@"课"];
    CHECK([edit isEqualToString:@"AB课文"]);
    BOOL caught = NO;
    @try { (void)[s substringWithRange:NSMakeRange(3,~0UL)]; }
    @catch (NSException *error) { caught = [error.name isEqualToString:@"NSRangeException"]; }
    CHECK(caught);
    return 0;
}
int main(void) {
    @autoreleasepool {
        int rc = string_ranges();
        if (!rc) rc = reflection();
        if (!rc) rc = files();
        if (!rc) rc = archive();
        return rc;
    }
}
