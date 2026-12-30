#include <XCTest/XCTest.h>
#include "guest.h"
extern BOOL __bx_loop_poll(uint64_t);

static atomic_uint completion;
@implementation XCTestExpectation {
    atomic_uint _count, _order;
}
- (instancetype)init { return [self initWithDescription:@"Expectation"]; }
- (instancetype)initWithDescription:(NSString *)text {
    if ((self=[super init])) {
        _expectationDescription=[text copy];
        _expectedFulfillmentCount=1;
    }
    return self;
}
- (void)fulfill {
    if (++_count==_expectedFulfillmentCount) _order=++completion;
}
- (unsigned)bx_count { return _count; }
- (unsigned)bx_order { return _order; }
@end

uint64_t bx_test_deadline(double seconds) {
    if (!(seconds>=0 && seconds<=86400)) return 0;
    return dispatch_time(DISPATCH_TIME_NOW,(int64_t)(seconds*NSEC_PER_SEC));
}
// An expectation may also be fulfilled directly on a worker queue, so the
// test deadline cannot be the only wakeup when no main work is scheduled.
BOOL bx_test_pump(uint64_t until) {
    uint64_t now=dispatch_time(DISPATCH_TIME_NOW,0);
    if (now>=until) return NO;
    __bx_loop_poll(until-now>5000000 ? now+5000000 : until);
    return YES;
}

static NSString *status(NSArray *items,BOOL ordered,BOOL expired,BOOL *done) {
    unsigned last=0;
    BOOL waiting=NO;
    *done=NO;
    for (XCTestExpectation *e in items) {
        if (![e isKindOfClass:XCTestExpectation.class] || e.expectedFulfillmentCount<1 ||
            e.expectedFulfillmentCount>INT32_MAX) return @"invalid expectation";
        NSString *prefix=e.expectationDescription ?: @"Expectation";
        if (e.inverted) {
            if (e.bx_count) return [prefix stringByAppendingString:@": inverted expectation fulfilled"];
            if (!expired) waiting=YES;
        } else if (!e.bx_order) {
            if (expired) return [prefix stringByAppendingString:@": timed out"];
            waiting=YES;
        } else if (e.assertForOverFulfill && e.bx_count>e.expectedFulfillmentCount) {
            return [prefix stringByAppendingString:@": fulfilled too many times"];
        } else {
            if (ordered && e.bx_order<=last) return [prefix stringByAppendingString:@": out of order"];
            last=e.bx_order;
        }
    }
    *done=!waiting;
    return nil;
}

NSString *bx_wait_expectations(NSArray *items,double timeout,BOOL ordered) {
    uint64_t end=bx_test_deadline(timeout);
    if (!items.count || !end) return @"invalid wait or no expectations";
    do {
        BOOL done;
        NSString *failure=status(items,ordered,NO,&done);
        if (failure || done) return failure;
    } while (bx_test_pump(end));
    BOOL done;
    return status(items,ordered,YES,&done);
}
