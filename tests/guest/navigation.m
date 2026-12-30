#import <UIKit/UIKit.h>

static UITextField *field(UIView *view, NSString *name, NSString *placeholder) {
    UITextField *f=[[UITextField alloc] initWithFrame:CGRectMake(24,42,250,42)];
    f.accessibilityIdentifier=name;
    f.placeholder=placeholder;
    f.borderStyle=UITextBorderStyleRoundedRect;
    [view addSubview:f];
    return f;
}
static UILabel *label(UIView *view, NSString *name) {
    UILabel *l=[[UILabel alloc] initWithFrame:CGRectMake(24,110,260,44)];
    l.accessibilityIdentifier=name;
    [view addSubview:l];
    return l;
}

@interface Editor : UIViewController @end
@implementation Editor {
    UITextField *name;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=@"Rename";
    self.view.backgroundColor=UIColor.whiteColor;
    name=field(self.view,@"name",@"Enter a title");
    UIBarButtonItem *save=[[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemSave
                                                                       target:self action:@selector(save:)];
    save.accessibilityIdentifier=@"save";
    self.navigationItem.rightBarButtonItem=save;
}
- (void)save:(UIBarButtonItem *)item {
    if (item!=self.navigationItem.rightBarButtonItem || !self.presentingViewController) return;
    [NSUserDefaults.standardUserDefaults setObject:name.text forKey:@"name"];
    [self dismissViewControllerAnimated:YES completion:^{
        [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"dismiss"];
    }];
}
@end

@interface Detail : UIViewController @end
@implementation Detail {
    UILabel *note;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=@"Blue Lake";
    self.view.backgroundColor=[UIColor colorWithRed:.89 green:.94 blue:1 alpha:1];
    note=label(self.view,@"note");
    UIBarButtonItem *edit=[[UIBarButtonItem alloc] initWithTitle:@"Edit" style:UIBarButtonItemStylePlain
                                                         target:nil action:@selector(edit)];
    edit.accessibilityIdentifier=@"edit";
    self.navigationItem.rightBarButtonItem=edit;
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    self.title=[NSUserDefaults.standardUserDefaults stringForKey:@"name"] ?: @"Blue Lake";
    note.text=@"Trip notes";
}
- (void)edit {
    UINavigationController *host=[[UINavigationController alloc] initWithRootViewController:[Editor new]];
    [self presentViewController:host animated:YES completion:^{
        if (self.presentedViewController==host)
            [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"present"];
    }];
}
@end

@interface Home : UIViewController @end
@implementation Home {
    UILabel *state;
    UITextField *search;
    UIButton *open;
    int count;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor=UIColor.whiteColor;
    self.title=@"Field notes";
    state=label(self.view,@"state");
    search=field(self.view,@"search",@"Filter");
    open=[UIButton buttonWithType:UIButtonTypeSystem];
    open.backgroundColor=UIColor.systemBlueColor;
    open.accessibilityIdentifier=@"open";
    [open setTitle:@"Open note" forState:UIControlStateNormal];
    [open setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
    [open addTarget:nil action:@selector(open:) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:open];
}
- (void)viewWillLayoutSubviews {
    [super viewWillLayoutSubviews];
    open.frame=CGRectMake(24,184,self.view.bounds.size.width-48,48);
}
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    state.text=[NSString stringWithFormat:@"Visit %d",++count];
}
- (void)open:(UIButton *)sender {
    [self showViewController:[Detail new] sender:sender];
}
@end

@interface Delegate : UIResponder <UIApplicationDelegate, UINavigationControllerDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation Delegate
- (void)navigationController:(UINavigationController *)nav didShowViewController:(UIViewController *)vc animated:(BOOL)animated {
    (void)animated;
    if (nav.topViewController==vc)
        [NSUserDefaults.standardUserDefaults setObject:vc.title forKey:@"shown"];
}
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
    (void)app; (void)options;
    self.window=[[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UINavigationController *nav=[[UINavigationController alloc] initWithRootViewController:[Home new]];
    nav.delegate=self;
    self.window.rootViewController=nav;
    [self.window makeKeyAndVisible];
    return YES;
}
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass(Delegate.class)); }
}
