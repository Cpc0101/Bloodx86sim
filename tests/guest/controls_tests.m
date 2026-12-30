#import <XCTest/XCTest.h>

@interface ControlTests : XCTestCase @end
@implementation ControlTests
- (void)testControls {
    XCUIApplication *app=[XCUIApplication new];
    [app launch];
    XCUIElement *alerts=app.switches[@"alerts"],*level=app.sliders[@"level"];
    XCUIElement *list=app.scrollViews[@"settings"],*status=app.staticTexts[@"state"];
    XCTAssertEqual(app.switches.count,1);
    XCTAssertEqual(app.sliders.count,1);
    XCTAssertTrue(list.hittable);
    XCTAssertEqualObjects(alerts.value,@"0");
    XCTAssertEqualObjects(alerts.label,@"Notifications");
    XCTAssertEqual(level.normalizedSliderPosition,0);
    XCTAssertFalse(app.buttons[@"reset"].exists);
    [app.buttons[@"edge"] tap]; // Only ten pixels of this control are visible.
    XCTAssertEqualObjects(status.value,@"Edit 1");
    [alerts tap];
    XCTAssertEqualObjects(alerts.value,@"1");
    [level adjustToNormalizedSliderPosition:.75];
    XCTAssertEqualWithAccuracy(level.normalizedSliderPosition,.75,.001);
    XCTAssertEqualWithAccuracy([level.value doubleValue],5,.001);
    XCTAssertThrows([level adjustToNormalizedSliderPosition:2]);
    [level swipeLeft];
    XCTAssertEqualObjects(status.value,@"Edit 4");
    [list swipeUp];
    XCTAssertEqualObjects(status.value,@"Scrolled");
    XCTAssertFalse(alerts.exists);
    XCTAssertTrue(app.buttons[@"reset"].hittable);
    [app.buttons[@"reset"] tap];
    XCTAssertEqualObjects(status.value,@"Reset");
    XCTAssertEqualObjects(alerts.value,@"0");
    XCTAssertEqual(level.normalizedSliderPosition,.5);
    [list swipeDown];
    XCTAssertEqual(alerts.frame.origin.y,38);
}
@end
