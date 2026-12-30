#include "guest.h"
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
extern id class_createInstance(Class, size_t);
extern id object_dispose(id);
extern id objc_autorelease(id);
extern Class objc_getClass(const char *);
static int disposed;

__attribute__((objc_root_class))
@interface Root { Class isa; long n; }
+ (id)create:(long)initial;
- (long)compute:(long)amount;
- (void)dealloc;
@end
@implementation Root
+ (id)create:(long)initial {
    Root *value = class_createInstance(self, 0);
    value->n = initial;
    return objc_autorelease(value);
}
- (long)compute:(long)amount { return n + amount; }
- (void)dealloc { ++disposed; object_dispose(self); }
@end

@interface Derived : Root
@end
@implementation Derived
- (long)compute:(long)amount { return 3 * [super compute:amount]; }
@end
@interface Derived (Extra)
- (long)extra;
@end
@implementation Derived (Extra)
- (long)extra { return [self compute:1] - 1; }
@end
int main(void) {
    @autoreleasepool {
        Root *r = [Root create:5];
        @autoreleasepool {
            Derived *d = [Derived create:9];
            CHECK([d compute:2] == 33 && [d extra] == 29);
            CHECK([r compute:-1] == 4 && !disposed && objc_getClass("Root"));
        }
        CHECK(disposed == 1);
    }
    CHECK(disposed == 2);
    return 0;
}
