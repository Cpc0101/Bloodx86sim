#import <Foundation/Foundation.h>

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
extern int setxattr(const char *, const char *, const void *, unsigned long, unsigned, int);
extern long getxattr(const char *, const char *, void *, unsigned long, unsigned, int);

int main(int argc, const char **argv) {
    @autoreleasepool {
        CHECK(argc == 2);
        const char action = argv[1][0];
        NSString *dir = @"/var/mobile/Documents/Notebook/笔记";
        NSString *file = @"/var/mobile/Documents/Notebook/笔记/message.bin";
        NSString *temp = @"/tmp/new.txt";
        NSString *cache = @"/var/mobile/Library/Caches/hint";
        NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
        NSUserDefaults *suite = [[NSUserDefaults alloc] initWithSuiteName:@"../name/测试"];
        NSFileManager *fs = NSFileManager.defaultManager;
        unsigned char bytes[32793];
        for (unsigned i = 0; i < sizeof bytes; ++i) bytes[i] = (i * 31) ^ (i >> 10);
        NSData *expected = [NSData dataWithBytes:bytes length:sizeof bytes];
        CHECK(![fs fileExistsAtPath:temp] && ![fs fileExistsAtPath:cache]);
        CHECK(![defaults objectForKey:@"fallback"]);
        if (action == 'w' || action == 'n') {
            CHECK(![fs fileExistsAtPath:file] && ![defaults objectForKey:@"draft"]);
            CHECK(![suite objectForKey:@"version"]);
            if (action == 'n') return 0;
            CHECK([NSHomeDirectory() isEqualToString:@"/var/mobile"]);
            [defaults registerDefaults:@{@"fallback": @"not persistent"}];
            [defaults setObject:@{@"title": @"First 🌿", @"parts": @[@4, @5], @"marker": expected}
                         forKey:@"draft"];
            [suite setInteger:42 forKey:@"version"];
            CHECK([suite synchronize] && [defaults synchronize]);
            CHECK([fs createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL]);
            CHECK([expected writeToFile:file options:NSDataWritingAtomic | NSDataWritingFileProtectionComplete
                                 error:NULL]);
            CHECK(!setxattr(file.fileSystemRepresentation, "org.test.note", "hello", 5, 0, 0));
            CHECK([expected writeToFile:temp atomically:YES] && [expected writeToFile:cache atomically:YES]);
            return 0;
        }
        NSDictionary *draft = [defaults dictionaryForKey:@"draft"];
        CHECK([draft[@"title"] isEqualToString:@"First 🌿"]);
        CHECK([draft[@"parts"][1] integerValue] == 5 && [draft[@"marker"] isEqual:expected]);
        CHECK([suite integerForKey:@"version"] == 42 && ![defaults objectForKey:@"version"]);
        CHECK([[NSData dataWithContentsOfFile:file] isEqual:expected]);
        NSDictionary *attr = [fs attributesOfItemAtPath:file error:NULL];
        CHECK([attr[NSFileProtectionKey] isEqualToString:NSFileProtectionComplete]);
        char buf[5];
        CHECK(getxattr(file.fileSystemRepresentation, "org.test.note", buf, sizeof buf, 0, 0) == 5);
        CHECK(buf[0] == 'h' && buf[4] == 'o');
        if (action == 'r') return 0;
        [defaults removeObjectForKey:@"draft"];
        [suite removeObjectForKey:@"version"];
        CHECK([fs removeItemAtPath:dir error:NULL]);
        return action == 'd' ? 0 : 89;
    }
}
