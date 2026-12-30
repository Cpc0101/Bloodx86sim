#include <XCTest/XCTest.h>
#include <objc/runtime.h>
static int suite,stage;
@interface Units : XCTestCase @end
@implementation Units
+ (void)setUp { ++suite; }
+ (void)tearDown { --suite; }
- (void)setUp {
    XCTAssertEqual(suite,1);
    XCTAssertEqual(stage,0);
    stage=1;
    [self addTeardownBlock:^{ stage=stage==2?3:-1; }];
    [self addTeardownBlock:^{ stage=stage==1?2:-1; }];
}
- (void)tearDown {
    XCTAssertEqual(stage,3);
    stage=0;
}
- (void)testNumbers {
    NSInteger a=-123;
    NSUInteger b=44;
    XCTAssertEqual(@(a).integerValue,a,@"negative value %ld",a);
    XCTAssertEqual(@(b).unsignedIntegerValue,b);
    XCTAssertEqualWithAccuracy(1.0/3,0.3333,0.0001);
    XCTAssertNotEqualObjects(@[ @42 ],@[ @43 ]);
    XCTAssertEqualObjects(@"sample",[@"sam" stringByAppendingString:@"ple"]);
    XCTAssertNotNil(self.name);
    XCTAssertGreaterThan(class_getInstanceSize(self.class),class_getInstanceSize(XCTestCase.class)-1);
}
- (void)testAsynchronous {
    XCTestExpectation *ready=[self expectationWithDescription:@"Ready twice"];
    ready.expectedFulfillmentCount=2;
    dispatch_async(dispatch_get_global_queue(0,0),^{ [ready fulfill]; });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,3000000),dispatch_get_main_queue(),^{ [ready fulfill]; });
    [self waitForExpectationsWithTimeout:1 handler:^(NSError *error) { XCTAssertNil(error); }];
    XCTestExpectation *no=[self expectationWithDescription:@"Do not fire"];
    no.inverted=YES;
    [self waitForExpectations:@[no] timeout:0.002];
}
- (void)testThrows {
    XCTAssertThrows([NSException raise:@"Expected" format:@"hello"]);
    XCTAssertNoThrow(([NSString stringWithFormat:@"%d",42]));
}
- (void)testSkip { XCTSkipIf(YES,@"Not available"); XCTFail(@"not reached"); }
- (void)testIgnored:(id)v { (void)v; XCTFail(@"not a parameterless test"); }
- (int)testReturnValue { return 3; }
@end

@interface Failures : XCTestCase @end
@implementation Failures
- (void)testAssertion {
    self.continueAfterFailure=NO;
    XCTAssertEqual(1,2,@"one & two <example>");
    XCTFail(@"not reached");
}
- (void)testThrown { [NSException raise:@"Example" format:@"unexpected"]; }
- (void)testTimeout {
    [self expectationWithDescription:@"never"];
    [self waitForExpectationsWithTimeout:0.002 handler:nil];
}
- (void)testOrder {
    XCTestExpectation *a=[self expectationWithDescription:@"A"];
    XCTestExpectation *b=[self expectationWithDescription:@"B"];
    [b fulfill]; [a fulfill];
    [self waitForExpectations:@[a,b] timeout:1 enforceOrder:YES];
}
- (void)testExcess {
    XCTestExpectation *e=[self expectationWithDescription:@"extra"];
    [e fulfill]; [e fulfill];
    [self waitForExpectationsWithTimeout:1 handler:nil];
}
@end
