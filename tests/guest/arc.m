#include <Foundation/Foundation.h>
#include "guest.h"
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)
static int released;
@interface Token : NSObject
@property(nonatomic) int value;
@end
@implementation Token
- (void)dealloc { ++released; }
@end
@interface Holder : NSObject
@property(atomic, strong) Token *token;
@property(atomic, copy) int (^read)(void);
@property(nonatomic, weak) Token *observed;
@end
@implementation Holder
@end
static void bind(Holder *h) {
    Token *t = [Token new];
    t.value = 13;
    h.token = t;
    h.observed = t;
    h.read = ^{ return t.value; };
}
int main(void) {
    @autoreleasepool {
        NSArray *empty=@[];
        NSDictionary *dict=@{};
        CHECK(empty && dict && !empty.count && !dict.count);
        CHECK([empty isEqual:[NSArray array]] && [dict isEqual:[NSDictionary dictionary]]);
        NSMutableArray *items=[NSMutableArray array];
        [items addObject:empty]; [items addObject:dict]; [items addObject:empty];
        [items removeObjectIdenticalTo:empty];
        CHECK(items.count==1 && items[0]==dict);
        [items removeAllObjects];
        CHECK(items.count==0);
        __weak Token *watch;
        @autoreleasepool {
            Holder *h = [Holder new];
            bind(h);
            CHECK(h.token.value == 13 && h.read() == 13);
            watch = h.observed;
            h.token = nil;
            CHECK(h.read() == 13 && !released);
            h.read = nil;
        }
        CHECK(!watch && released == 1);
        __weak NSString *s;
        @autoreleasepool {
            __attribute__((objc_precise_lifetime)) NSString *owner = [NSString stringWithUTF8String:"guest"];
            s = owner;
            CHECK([s isEqualToString:@"guest"]);
        }
        CHECK(!s);
        @autoreleasepool {
            Holder *h = [Holder new];
            bind(h);
            watch = h.token;
            CHECK(watch && ![h isEqual:watch]);
        }
        CHECK(!watch && released == 2);
    }
    return 0;
}
