#import <UIKit/UIKit.h>

@interface Form : UIViewController <UITextFieldDelegate>
@end
@implementation Form {
    UITextField *_name, *_private;
    UILabel *_status, *_count;
    NSUInteger edits;
}
- (UITextField *)field:(NSString *)name y:(CGFloat)y {
    UITextField *input=[[UITextField alloc] initWithFrame:CGRectMake(20,y,275,42)];
    input.borderStyle=UITextBorderStyleRoundedRect;
    input.accessibilityIdentifier=name;
    input.delegate=self;
    [input addTarget:self action:@selector(changed:) forControlEvents:UIControlEventEditingChanged];
    [input addTarget:self action:@selector(entered:) forControlEvents:UIControlEventEditingDidEndOnExit];
    [self.view addSubview:input];
    return input;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor=UIColor.whiteColor;
    _name=[self field:@"name" y:45];
    _name.placeholder=@"收件人";
    _private=[self field:@"memo" y:105];
    _private.placeholder=@"Private memo";
    _private.secureTextEntry=YES;
    _status=[[UILabel alloc] initWithFrame:CGRectMake(20,165,275,32)];
    _status.accessibilityIdentifier=@"status";
    _status.text=@"Ready";
    [self.view addSubview:_status];
    _count=[[UILabel alloc] initWithFrame:CGRectMake(20,200,275,32)];
    _count.accessibilityIdentifier=@"count";
    [self.view addSubview:_count];
}
- (void)changed:(UITextField *)sender {
    (void)sender;
    _count.text=[NSString stringWithFormat:@"%lu",++edits];
}
- (void)entered:(UITextField *)sender {
    _status.text=sender==_name ? [@"你好，" stringByAppendingString:sender.text] : @"Done";
}
- (BOOL)textFieldShouldEndEditing:(UITextField *)field {
    return ![field.text isEqualToString:@"hold"];
}
- (BOOL)textField:(UITextField *)field shouldChangeCharactersInRange:(NSRange)range
    replacementString:(NSString *)value {
    return NSMaxRange(range)==field.text.length && ![value containsString:@"!"];
}
- (BOOL)textFieldShouldReturn:(UITextField *)field { return field.hasText; }
@end
@interface Delegate : UIResponder <UIApplicationDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation Delegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
    (void)app; (void)options;
    self.window=[[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController=[Form new];
    [self.window makeKeyAndVisible];
    return YES;
}
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass(Delegate.class)); }
}
