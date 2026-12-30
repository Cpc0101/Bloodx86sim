#import <Foundation/Foundation.h>

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main(void) {
    @autoreleasepool {
        NSBundle *bundle = [NSBundle mainBundle];
        CHECK(bundle && [bundle.bundleURL.path isEqualToString:bundle.bundlePath]);
        CHECK([bundle.bundleIdentifier isEqualToString:@"org.example.Sample"]);
        CHECK([bundle.infoDictionary[@"CFBundlePackageType"] isEqualToString:@"APPL"]);
        CHECK([[bundle objectForInfoDictionaryKey:@"CFBundleName"] isEqualToString:@"Sample"]);
        CHECK([bundle.executablePath hasSuffix:@"/Sample.app/Sample"]);
        CHECK([bundle.executableURL.path isEqualToString:bundle.executablePath]);
        CHECK([bundle.resourceURL.path hasSuffix:@"/Sample.app/Resources"]);
        NSURL *url = [bundle URLForResource:@"data" withExtension:@"txt" subdirectory:@"Tests/Nested"];
        CHECK([url.path isEqualToString:[bundle pathForResource:@"Tests/Nested/data.txt" ofType:nil]]);
        CHECK([url.path hasSuffix:@"Tests/Nested/data.txt"]);
        NSData *data = [NSData dataWithContentsOfURL:url];
        CHECK(data.length == 5);
        CHECK([[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] isEqualToString:@"hello"]);
        CHECK([NSLocalizedString(@"test", @"") isEqualToString:@"你好"]);
        CHECK([NSLocalizedString(@"unknown", @"") isEqualToString:@"unknown"]);
        CHECK([[bundle localizedStringForKey:@"absent" value:@"value" table:@"Other"] isEqualToString:@"value"]);
        CHECK(![bundle URLForResource:@"../Info" withExtension:@"plist"]);
        CHECK(![bundle URLForResource:@"data" withExtension:@"txt" subdirectory:@"../Tests"]);
        CHECK(![bundle pathForResource:@"missing" ofType:@"txt"]);
        NSFileManager *fs = [NSFileManager defaultManager];
        CHECK([fs contentsOfDirectoryAtPath:bundle.resourcePath error:NULL].count == 2);
        CHECK(![data writeToFile:url.path atomically:NO]);
        CHECK(![data writeToFile:url.path atomically:YES]);
        CHECK(![fs removeItemAtPath:url.path error:NULL]);
        NSString *newFile = [bundle.resourcePath stringByAppendingPathComponent:@"new"];
        CHECK(![fs createFileAtPath:newFile contents:data attributes:nil]);
        CHECK(![fs createDirectoryAtPath:newFile withIntermediateDirectories:NO attributes:nil error:NULL]);
        CHECK(![NSData dataWithContentsOfFile:[bundle.bundlePath stringByAppendingPathComponent:@"sibling"]]);
    }
    return 0;
}
