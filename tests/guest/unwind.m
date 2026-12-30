#include <Foundation/Foundation.h>
#include "guest.h"
extern int printf(const char *, ...);
static int cleaned;
static void cleanup(int *n) { cleaned += *n; }
__attribute__((noinline)) static void fail(id obj) {
    int n __attribute__((cleanup(cleanup))) = 37;
    @throw obj;
}
__attribute__((noinline)) static int handle(id input, int expected) {
    volatile int value = 11;
    @try {
        fail(input);
        return 1;
    } @catch (NSException *e) {
        if (expected != 1 || e != input || ![e.name isEqualToString:@"x"]) return 2;
    } @catch (id e) {
        if (expected != 2 || e != input) return 3;
    }
    return value == 11 && cleaned == 37 * expected ? 0 : 4;
}
int main(void) {
    @autoreleasepool {
        int first = handle([NSException exceptionWithName:@"x" reason:@"probe" userInfo:nil], 1);
        if (first) return first;
        int second = handle(@"test", 2);
        if (second) return 10 + second;
    }
    printf("typed and id catches, cleanups=%d\n", cleaned);
    return 0;
}
