#include <Foundation/Foundation.h>
#include "cf.h"
extern long write(int, const void *, size_t);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
static int output(NSData *data) {
    const uint8_t *bytes = data.bytes;
    size_t left = data.length;
    if (!bytes || !left) return 2;
    while (left) {
        long n = write(1, bytes, left);
        if (n <= 0) return 2;
        bytes += n;
        left -= n;
    }
    return 0;
}
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 2) return 1;
        void *buffer = CFDataCreateMutable(NULL, 0);
        for (;;) {
            uint8_t block[4096];
            long n = read(0, block, sizeof block);
            CHECK(n >= 0);
            if (!n) break;
            CFDataAppendBytes(buffer, block, n);
        }
        NSData *data = (id)buffer;
        NSError *err = nil;
        id obj;
        if (!strcmp(argv[1], "unarchive")) {
            obj = [NSKeyedUnarchiver unarchivedObjectOfClass:[NSObject class] fromData:data error:&err];
        } else {
            unsigned flags = !strcmp(argv[1], "scalar") ? NSJSONReadingFragmentsAllowed : 0;
            obj = [NSJSONSerialization JSONObjectWithData:data options:flags error:&err];
        }
        CFRelease(buffer);
        if (!obj) return err && err.code ? 3 : 4;
        CHECK(!err);
        if (!strcmp(argv[1], "archive")) {
            NSData *encoded = [NSKeyedArchiver archivedDataWithRootObject:obj requiringSecureCoding:YES error:&err];
            CHECK(encoded && !err);
            id copy = [NSKeyedUnarchiver unarchivedObjectOfClass:[NSObject class] fromData:encoded error:&err];
            CHECK(copy && !err && [copy isEqual:obj]);
            return output(encoded);
        }
        unsigned options = NSJSONWritingSortedKeys | NSJSONWritingWithoutEscapingSlashes | NSJSONWritingPrettyPrinted;
        if (!strcmp(argv[1], "scalar")) options |= NSJSONWritingFragmentsAllowed;
        NSData *encoded = [NSJSONSerialization dataWithJSONObject:obj options:options error:&err];
        CHECK(!err && encoded);
        return output(encoded);
    }
}
