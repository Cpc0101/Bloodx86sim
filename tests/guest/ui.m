#include <UIKit/UIKit.h>
extern void exit(int) __attribute__((noreturn));
#define CHECK(x) do { if (!(x)) exit(__LINE__); } while (0)
static int stage;
@interface Controller : UIViewController @end
@implementation Controller {
    UIButton *_button;
    UILabel *_status;
}
- (void)viewDidLoad {
    CHECK(stage++==0 && self.isViewLoaded);
    UIView *outer=[[UIView alloc] initWithFrame:CGRectMake(11,10,162,73)];
    outer.bounds=CGRectMake(4,5,162,73);
    outer.backgroundColor=[UIColor colorWithRed:0 green:0 blue:1 alpha:1];
    [self.view addSubview:outer];
    _button=[UIButton buttonWithType:UIButtonTypeCustom];
    _button.frame=CGRectMake(6,8,110,32);
    _button.tag=33;
    _button.backgroundColor=UIColor.redColor;
    _button.accessibilityIdentifier=@"test";
    [_button setTitle:@"Press" forState:UIControlStateNormal];
    [_button setTitle:@"Done" forState:UIControlStateSelected];
    [_button setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
    [_button addTarget:self action:@selector(pressed:) forControlEvents:UIControlEventTouchUpInside];
    [_button addTarget:self action:@selector(pressed:) forControlEvents:UIControlEventTouchUpInside];
    [_button addTarget:self action:@selector(fail) forControlEvents:UIControlEventTouchDown];
    [_button removeTarget:self action:@selector(fail) forControlEvents:UIControlEventTouchDown];
    [outer addSubview:_button];
    _status=[[UILabel alloc] initWithFrame:CGRectMake(7,40,150,32)];
    _status.textColor=UIColor.whiteColor;
    _status.text=@"Ready";
    [outer addSubview:_status];
    UIView *v=[[UIView alloc] initWithFrame:CGRectMake(0,0,40,40)];
    [outer addSubview:v];
    CHECK([self.view hitTest:CGPointMake(26,21) withEvent:nil]==v);
    [outer bringSubviewToFront:_button];
    CHECK([self.view hitTest:CGPointMake(26,21) withEvent:nil]==_button);
    [v removeFromSuperview];
    CHECK(!v.superview && outer.subviews.count==2);
    CHECK([self.view viewWithTag:33]==_button && [_button isDescendantOfView:self.view]);
    CHECK([self.view hitTest:CGPointMake(123,21) withEvent:nil]==outer);
}
- (void)fail { exit(65); }
- (void)pressed:(UIButton *)b {
    CHECK(!b.selected && b==_button && b.window.keyWindow && !b.highlighted);
    b.selected=YES;
    b.backgroundColor=UIColor.blackColor;
    dispatch_after(dispatch_time(0,20000000),dispatch_get_main_queue(),^{
        self->_status.text=@"Callback";
    });
}
- (void)viewWillAppear:(BOOL)animated { CHECK(!animated && stage++==1); }
- (void)viewDidAppear:(BOOL)animated { CHECK(!animated && stage++==2); }
@end
@interface Delegate : UIResponder <UIApplicationDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation Delegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)opts {
    CHECK(app.delegate==self && !opts);
    self.window=[[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController=[Controller new];
    [self.window makeKeyAndVisible];
    return YES;
}
- (void)applicationDidBecomeActive:(UIApplication *)app { CHECK(app.keyWindow==self.window && stage++==3); }
- (void)applicationWillResignActive:(UIApplication *)app { (void)app; CHECK(stage++==4); }
- (void)applicationDidEnterBackground:(UIApplication *)app { (void)app; CHECK(stage++==5); }
- (void)applicationWillEnterForeground:(UIApplication *)app { (void)app; CHECK(stage==6); stage=3; }
- (void)applicationWillTerminate:(UIApplication *)app { (void)app; CHECK(stage==6); }
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass([Delegate class])); }
}
