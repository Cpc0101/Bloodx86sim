#import <XCTest/XCTest.h>
#import <UIKit/UIKit.h>

@interface NavigationTests : XCTestCase @end
@implementation NavigationTests
- (void)testNavigation {
    XCUIApplication *app=[XCUIApplication new];
    [app launch];
    UINavigationController *nav=(UINavigationController *)UIApplication.sharedApplication.keyWindow.rootViewController;
    NSUserDefaults *settings=NSUserDefaults.standardUserDefaults;
    UIViewController *home=nav.topViewController;
    XCUIElement *title=app.staticTexts[@"navigation.title"];
    XCTAssertEqualObjects(title.value, @"Field notes");
    XCTAssertEqualObjects(app.staticTexts[@"state"].value,@"Visit 1");
    XCTAssertEqual(home.navigationController,nav);
    XCTAssertEqual(home.view.nextResponder,home);
    XCTAssertFalse(app.buttons[@"navigation.back"].exists);
    XCTAssertEqual(app.buttons[@"open"].frame.origin.y,228);
    XCUIElement *search=app.textFields[@"search"];
    [search tap];
    [search typeText:@"Lake"];
    [app.buttons[@"open"] tap];
    XCTAssertEqual(nav.viewControllers.count,2ul);
    XCTAssertNil(home.view.window);
    XCTAssertFalse(search.exists);
    XCTAssertEqualObjects(title.value,@"Blue Lake");
    XCTAssertEqualObjects([settings stringForKey:@"shown"],@"Blue Lake");
    UIViewController *detail=nav.topViewController;
    [app.buttons[@"edit"] tap];
    XCTAssertTrue([settings boolForKey:@"present"]);
    XCTAssertEqual(nav.visibleViewController,detail.presentedViewController);
    XCTAssertFalse(app.buttons[@"navigation.back"].exists);
    XCTAssertEqualObjects(title.value,@"Rename");
    [app.textFields[@"name"] tap];
    [app typeText:@"Forest"];
    [app.buttons[@"save"] tap];
    XCTAssertTrue([settings boolForKey:@"dismiss"]);
    XCTAssertNil(detail.presentedViewController);
    XCTAssertEqualObjects(title.value,@"Forest");
    XCTAssertFalse(app.textFields[@"name"].exists);
    [app.buttons[@"navigation.back"] tap];
    XCTAssertNil(detail.parentViewController);
    XCTAssertEqual(nav.topViewController,home);
    XCTAssertEqualObjects(app.staticTexts[@"state"].value,@"Visit 2");
    XCTAssertEqualObjects(search.value,@"Lake");
    XCTAssertThrows([search typeText:@"stale focus"]);
    XCTAssertNil([nav popViewControllerAnimated:NO]);
    [nav setNavigationBarHidden:YES animated:NO];
    XCTAssertEqual(app.buttons[@"open"].frame.origin.y,184);
    [nav setNavigationBarHidden:NO animated:NO];
    UIViewController *a=[UIViewController new],*b=[UIViewController new];
    [nav pushViewController:a animated:NO];
    [nav pushViewController:b animated:NO];
    XCTAssertThrows([nav pushViewController:a animated:NO]);
    XCTAssertEqual(nav.viewControllers.count,3ul);
    XCTAssertEqual([nav popToRootViewControllerAnimated:NO].count,2ul);
    XCTAssertNil(a.parentViewController);
    XCTAssertNil(b.parentViewController);
    XCTAssertEqualObjects(nav.childViewControllers,(@[home]));
    XCTAssertEqual(nav.visibleViewController,home);
}
@end
