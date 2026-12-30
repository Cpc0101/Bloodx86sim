#import <XCTest/XCTest.h>

@interface InputTests : XCTestCase @end
@implementation InputTests
- (void)testEdit {
    XCUIApplication *app=[XCUIApplication new];
    [app launch];
    XCTAssertEqual(app.textFields.count,1);
    XCTAssertEqual(app.secureTextFields.count,1);
    XCUIElement *name=app.textFields[@"name"], *memo=app.secureTextFields[@"memo"];
    XCTAssertEqualObjects(name.label,@"收件人");
    XCTAssertThrows([name typeText:@"missing focus"]);
    [name tap];
    [name typeText:XCUIKeyboardKeyReturn]; // delegate refuses an empty line
    [name typeText:@"你好🌱"];
    [name typeText:XCUIKeyboardKeyDelete];
    XCTAssertEqualObjects(name.value,@"你好");
    [name typeText:@"!"]; // vetoed by the delegate
    XCTAssertEqualObjects(app.staticTexts[@"count"].label,@"2");
    [app typeText:@"é\b小雨\n"];
    XCTAssertEqualObjects(name.value,@"你好小雨");
    XCTAssertEqualObjects(app.staticTexts[@"status"].label,@"你好，你好小雨");
    [memo tap];
    [memo typeText:@"note"];
    XCTAssertEqualObjects(memo.value,@"****");
    [memo typeText:XCUIKeyboardKeyReturn];
    XCTAssertEqualObjects(app.staticTexts[@"status"].label,@"Done");
    XCTAssertThrows([memo typeText:@"no longer focused"]);
}
@end
