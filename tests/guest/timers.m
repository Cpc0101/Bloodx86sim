#import <XCTest/XCTest.h>

@interface TimerTests : XCTestCase
@property(nonatomic,strong) XCTestExpectation *event;
@end
@implementation TimerTests
- (void)testDates {
    NSDate *now = [NSDate new];
    NSDate *then = [NSDate dateWithTimeIntervalSince1970:42];
    XCTAssertGreaterThan(now.timeIntervalSince1970, 1700000000);
    XCTAssertEqual([now compare:then], NSOrderedDescending);
    XCTAssertEqual([then earlierDate:now], then);
    XCTAssertEqualObjects(then, [[NSDate alloc] initWithTimeIntervalSince1970:42]);
    XCTAssertEqualWithAccuracy(then.timeIntervalSinceReferenceDate, 42 - NSTimeIntervalSince1970, 0.001);
    XCTAssertEqualWithAccuracy([[then dateByAddingTimeInterval:1.25] timeIntervalSinceDate:then], 1.25, 0.001);
}
- (void)onTimer:(NSTimer *)timer {
    XCTAssertTrue(NSThread.isMainThread);
    XCTAssertEqualObjects(timer.userInfo, @"payload");
    XCTAssertEqualObjects(NSRunLoop.currentRunLoop.currentMode, NSDefaultRunLoopMode);
    [self.event fulfill];
}
- (void)testOneShot {
    self.event = [self expectationWithDescription:@"target and selector"];
    NSTimer *timer = [NSTimer scheduledTimerWithTimeInterval:300 target:self selector:@selector(onTimer:)
                                                   userInfo:@"payload" repeats:NO];
    timer.fireDate = [NSDate dateWithTimeIntervalSinceNow:0.001];
    [self waitForExpectations:@[self.event] timeout:1];
    XCTAssertFalse(timer.valid);
    XCTAssertNil(timer.userInfo);
    XCTAssertNil(NSRunLoop.currentRunLoop.currentMode);
}
- (void)testRepeating {
    __block int calls = 0;
    XCTestExpectation *done = [self expectationWithDescription:@"repeats"];
    NSTimer *timer = [NSTimer scheduledTimerWithTimeInterval:0.002 repeats:YES block:^(NSTimer *timer) {
        if (++calls == 1) {
            [timer fire]; // never deliver recursively
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.006]];
            XCTAssertEqual(calls, 1);
        } else if (calls == 3) {
            [timer invalidate];
            [done fulfill];
        }
    }];
    [self waitForExpectations:@[done] timeout:1];
    [timer fire];
    XCTAssertFalse(timer.isValid);
    XCTAssertEqual(calls, 3);
}
- (void)testModes {
    __block int calls = 0;
    NSRunLoop *loop = NSRunLoop.currentRunLoop;
    NSTimer *timer = [NSTimer timerWithTimeInterval:0 repeats:NO block:^(NSTimer *t) {
        (void)t;
        ++calls;
        XCTAssertEqualObjects(loop.currentMode, @"Custom");
    }];
    [loop addTimer:timer forMode:@"Custom"];
    [loop addTimer:timer forMode:@"Custom"];
    XCTAssertNotNil([loop limitDateForMode:@"Custom"]);
    [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.002]];
    XCTAssertEqual(calls, 0);
    XCTAssertTrue([loop runMode:@"Custom" beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]]);
    XCTAssertNil([loop limitDateForMode:@"Custom"]);
    XCTAssertEqual(calls, 1);
    [loop addTimer:[NSTimer timerWithTimeInterval:0 repeats:NO block:^(NSTimer *t) {
        (void)t;
        ++calls;
    }] forMode:NSRunLoopCommonModes];
    [loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.002]];
    XCTAssertEqual(calls, 2);
}
- (void)testWorker {
    XCTestExpectation *done = [self expectationWithDescription:@"worker to main"];
    [NSThread detachNewThreadWithBlock:^{
        NSRunLoop *worker = NSRunLoop.currentRunLoop;
        [NSTimer scheduledTimerWithTimeInterval:0.002 repeats:NO block:^(NSTimer *timer) {
            (void)timer;
            if (!NSThread.isMainThread && worker != NSRunLoop.mainRunLoop)
                [NSRunLoop.mainRunLoop performBlock:^{ if (NSThread.isMainThread) [done fulfill]; }];
        }];
        [worker runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
    }];
    [self waitForExpectations:@[done] timeout:1];
}
- (void)testDispatchTimers {
    // Far more timers than available guest threads. Releasing inside
    // the event must not dispose its captures before cancellation runs.
    XCTestExpectation *done = [self expectationWithDescription:@"dispatch source cancellation"];
    done.expectedFulfillmentCount = 160;
    __block int active = 0;
    for (int i = 0; i < 160; ++i) {
        dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,dispatch_get_main_queue());
        XCTAssertTrue(t != NULL);
        if (!t) return;
        dispatch_source_set_timer(t, DISPATCH_TIME_NOW, DISPATCH_TIME_FOREVER, 0);
        dispatch_source_set_event_handler(t, ^{
            if (NSThread.isMainThread && dispatch_source_get_data(t) == 1) ++active;
            dispatch_source_cancel(t);
            dispatch_release(t);
        });
        dispatch_source_set_cancel_handler(t, ^{ [done fulfill]; });
        dispatch_resume(t);
    }
    [self waitForExpectations:@[done] timeout:2];
    XCTAssertEqual(active,160);
    for (int i = 0; i < 500; ++i) {
        dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,dispatch_get_main_queue());
        XCTAssertTrue(t != NULL);
        if (!t) return;
        dispatch_source_set_event_handler(t, ^{ XCTFail(@"unarmed timer"); });
        dispatch_resume(t);
        dispatch_source_cancel(t);
        dispatch_release(t);
    }
}
@end
