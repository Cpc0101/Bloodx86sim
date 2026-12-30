#import <XCTest/XCTest.h>

@interface TideTests : XCTestCase @end
@implementation TideTests {
    XCUIApplication *_app;
}
- (void)setUp {
    [super setUp];
    self.continueAfterFailure=NO;
    _app=[XCUIApplication new];
    [_app launch];
    [_app.buttons[@"focus"] tap];
    [_app.buttons[@"preset2"] tap];
}
- (void)testDuration {
    XCTAssertTrue(NSBundle.mainBundle.bundleIdentifier.length > 0);
    XCUIElement *clock=_app.staticTexts[@"time"];
    XCTAssertTrue(clock.exists);
    XCTAssertEqualObjects(clock.label,@"25:00");
    XCTAssertTrue(_app.buttons[@"increase"].isHittable);
    [_app.buttons[@"increase"] tap];
    XCTAssertEqualObjects(clock.label,@"26:00");
    [_app.buttons[@"decrease"] tap];
    XCTAssertEqualObjects(clock.label,@"25:00");
    [_app.buttons[@"break"] tap];
    XCTAssertTrue(_app.buttons[@"break"].isSelected);
    [_app.buttons[@"preset1"] tap];
    XCTAssertEqualObjects(clock.value,@"05:00");
    XCTAssertFalse(_app.buttons[@"missing"].exists);
}
- (void)testStartAndPause {
    XCUIElement *toggle=_app.buttons[@"toggle"];
    XCTAssertTrue([toggle waitForExistenceWithTimeout:0.5]);
    XCTAssertGreaterThan(toggle.frame.size.width,100);
    [toggle tap];
    XCTAssertEqualObjects(toggle.label,@"Pause");
    [toggle tap];
    XCTAssertEqualObjects(toggle.label,@"Resume");
    [_app.buttons[@"reset"] tap];
    XCTAssertEqualObjects(toggle.label,@"Start focus");
}
@end
