#import <UIKit/UIKit.h>

@interface Options : UIViewController <UIScrollViewDelegate>
@end
@implementation Options {
    UIScrollView *list;
    UISwitch *alerts;
    UISlider *level;
    UILabel *status;
    int changes, events;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor=UIColor.whiteColor;
    list=[[UIScrollView alloc] initWithFrame:CGRectMake(10,20,280,180)];
    list.contentSize=CGSizeMake(280,360);
    list.accessibilityIdentifier=@"settings";
    list.delegate=self;
    [self.view addSubview:list];
    alerts=[[UISwitch alloc] initWithFrame:CGRectMake(18,18,51,31)];
    alerts.accessibilityIdentifier=@"alerts";
    alerts.accessibilityLabel=@"Notifications";
    alerts.onTintColor=UIColor.redColor;
    [alerts addTarget:self action:@selector(changed:) forControlEvents:UIControlEventValueChanged];
    [list addSubview:alerts];
    level=[[UISlider alloc] initWithFrame:CGRectMake(16,74,240,36)];
    level.accessibilityIdentifier=@"level";
    level.minimumValue=-10;
    level.maximumValue=10;
    level.value=-20;
    level.minimumTrackTintColor=UIColor.blueColor;
    [level addTarget:self action:@selector(changed:) forControlEvents:UIControlEventValueChanged];
    [list addSubview:level];
    UIButton *edge=[UIButton buttonWithType:UIButtonTypeSystem];
    edge.frame=CGRectMake(16,170,100,42);
    edge.accessibilityIdentifier=@"edge";
    edge.backgroundColor=UIColor.blueColor;
    [edge addTarget:self action:@selector(changed:) forControlEvents:UIControlEventTouchUpInside];
    [list addSubview:edge];
    UIButton *reset=[UIButton buttonWithType:UIButtonTypeSystem];
    reset.frame=CGRectMake(16,285,120,48);
    reset.accessibilityIdentifier=@"reset";
    [reset setTitle:@"Reset" forState:UIControlStateNormal];
    [reset addTarget:self action:@selector(reset) forControlEvents:UIControlEventTouchUpInside];
    [list addSubview:reset];
    status=[[UILabel alloc] initWithFrame:CGRectMake(20,204,220,32)];
    status.accessibilityIdentifier=@"state";
    status.text=@"Ready";
    [self.view addSubview:status];
}
- (void)changed:(UIControl *)sender {
    if (sender==alerts) level.continuous=!alerts.on;
    status.text=[NSString stringWithFormat:@"Edit %d",++changes];
}
- (void)reset {
    [level setValue:0 animated:YES];
    [alerts setOn:NO animated:YES];
    level.continuous=YES;
    [list scrollRectToVisible:alerts.frame animated:YES];
}
- (void)scrollViewWillBeginDragging:(UIScrollView *)sender {
    events=sender.dragging && sender.tracking ? 1 : 0;
}
- (void)scrollViewDidScroll:(UIScrollView *)sender {
    if (events==1 && sender.dragging) ++events;
}
- (void)scrollViewDidEndDragging:(UIScrollView *)sender willDecelerate:(BOOL)decelerate {
    CGPoint p=[alerts convertPoint:CGPointZero toView:self.view];
    CGRect rect=[list convertRect:alerts.frame toView:nil];
    CGPoint q=[alerts convertPoint:p fromView:self.view];
    BOOL ok=p.x==28 && p.y==38-list.contentOffset.y && rect.origin.y==p.y && !q.x && !q.y;
    if (events==2 && !sender.dragging && !decelerate && ok) status.text=@"Scrolled";
    else status.text=@"Invalid";
}
- (void)scrollViewDidEndScrollingAnimation:(UIScrollView *)sender {
    if (sender.contentOffset.y==18) status.text=@"Reset";
}
@end
@interface Delegate : UIResponder <UIApplicationDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation Delegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
    (void)app; (void)options;
    self.window=[[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController=[Options new];
    [self.window makeKeyAndVisible];
    return YES;
}
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass(Delegate.class)); }
}
