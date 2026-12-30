#include "ui_internal.h"

@interface UIViewController (BXContainment)
- (void)bx_willRemove;
@end
@interface UIBarButtonItem ()
@property(nonatomic,weak) UINavigationBar *bx_bar;
@end
@interface UINavigationItem ()
@property(nonatomic,weak) UINavigationBar *bx_bar;
@end
@interface UINavigationBar ()
@property(nonatomic,weak) UINavigationController *bx_navigation;
- (void)bx_refresh;
@end

@implementation UIBarButtonItem
- (instancetype)init { if ((self=[super init])) _enabled=YES; return self; }
- (instancetype)initWithTitle:(NSString *)title style:(UIBarButtonItemStyle)style target:(id)target action:(SEL)action {
    if ((self=[self init])) { _title=[title copy]; _target=target; _action=action; _style=style; }
    return self;
}
- (instancetype)initWithBarButtonSystemItem:(UIBarButtonSystemItem)item target:(id)target action:(SEL)action {
    NSString *title;
    switch (item) {
        case UIBarButtonSystemItemDone: title=@"Done"; break;
        case UIBarButtonSystemItemCancel: title=@"Cancel"; break;
        case UIBarButtonSystemItemEdit: title=@"Edit"; break;
        case UIBarButtonSystemItemSave: title=@"Save"; break;
        case UIBarButtonSystemItemAdd: title=@"+"; break;
        case UIBarButtonSystemItemTrash: title=@"Delete"; break;
        case UIBarButtonSystemItemClose: title=@"Close"; break;
        default: return nil;
    }
    return [self initWithTitle:title style:item==UIBarButtonSystemItemDone?UIBarButtonItemStyleDone:UIBarButtonItemStylePlain
                        target:target action:action];
}
- (void)setTitle:(NSString *)title { _title=[title copy]; [_bx_bar setNeedsLayout]; }
- (void)setStyle:(UIBarButtonItemStyle)s { _style=s; [_bx_bar setNeedsLayout]; }
- (void)setEnabled:(BOOL)enabled { _enabled=enabled; [_bx_bar setNeedsLayout]; }
- (void)setAccessibilityIdentifier:(NSString *)name { _accessibilityIdentifier=[name copy]; [_bx_bar setNeedsLayout]; }
@end

@implementation UINavigationItem
- (instancetype)initWithTitle:(NSString *)title { if ((self=[super init])) _title=[title copy]; return self; }
- (void)setTitle:(NSString *)title { _title=[title copy]; [_bx_bar setNeedsLayout]; }
- (void)setHidesBackButton:(BOOL)flag { _hidesBackButton=flag; [_bx_bar setNeedsLayout]; }
- (void)setLeftBarButtonItem:(UIBarButtonItem *)item {
    _leftBarButtonItem=item;
    [_bx_bar setNeedsLayout];
}
- (void)setRightBarButtonItem:(UIBarButtonItem *)item {
    _rightBarButtonItem=item;
    [_bx_bar setNeedsLayout];
}
- (void)setHidesBackButton:(BOOL)flag animated:(BOOL)a { (void)a; self.hidesBackButton=flag; }
- (void)setLeftBarButtonItem:(UIBarButtonItem *)item animated:(BOOL)a { (void)a; self.leftBarButtonItem=item; }
- (void)setRightBarButtonItem:(UIBarButtonItem *)item animated:(BOOL)a { (void)a; self.rightBarButtonItem=item; }
@end

@implementation UINavigationBar {
    UILabel *_title;
    UIButton *_left, *_right;
    UIView *_separator;
    NSArray *_items;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        self.backgroundColor=UIColor.systemBackgroundColor;
        self.clipsToBounds=YES;
        _title=[UILabel new];
        _title.accessibilityIdentifier=@"navigation.title";
        _title.clipsToBounds=YES;
        _title.font=[UIFont boldSystemFontOfSize:17];
        _title.textAlignment=NSTextAlignmentCenter;
        [self addSubview:_title];
        _left=[UIButton new];
        _right=[UIButton new];
        for (UIButton *button in @[_left, _right]) {
            button.clipsToBounds=YES;
            [button addTarget:self action:@selector(pressed:) forControlEvents:UIControlEventTouchUpInside];
            [self addSubview:button];
        }
        _separator=[UIView new];
        _separator.backgroundColor=[UIColor colorWithWhite:0 alpha:.14];
        [self addSubview:_separator];
    }
    return self;
}
- (void)setBarTintColor:(UIColor *)color {
    _barTintColor=color;
    self.backgroundColor=color ?: UIColor.systemBackgroundColor;
}
- (void)setTintColor:(UIColor *)color { [super setTintColor:color]; [self setNeedsLayout]; }
- (void)bx_refresh {
    NSMutableArray *items=[NSMutableArray array];
    for (UIViewController *vc in _bx_navigation.viewControllers) [items addObject:vc.navigationItem];
    self.topItem.bx_bar=nil;
    _items=[items copy];
    self.topItem.bx_bar=self;
    [self setNeedsLayout];
}
- (UINavigationItem *)topItem { return _items.lastObject; }
- (UINavigationItem *)backItem { return _items.count>1 ? _items[_items.count-2] : nil; }
- (NSArray *)items { return _items; }
- (void)pressed:(UIButton *)sender {
    UIBarButtonItem *item=sender==_left?self.topItem.leftBarButtonItem:self.topItem.rightBarButtonItem;
    if (item && item.enabled) {
        id target=item.target;
        if (!target) {
            for (UIResponder *v=_bx_navigation.topViewController; v; v=v.nextResponder)
                if ([v respondsToSelector:item.action]) { target=v; break; }
        }
        if (target) [UIApplication.sharedApplication sendAction:item.action to:target from:item forEvent:nil];
    } else if (!item && sender==_left && !self.topItem.hidesBackButton) {
        [_bx_navigation popViewControllerAnimated:YES];
    }
}
- (void)bx_show:(UIBarButtonItem *)item button:(UIButton *)button back:(BOOL)back {
    button.hidden=!item && !back;
    if (button.hidden) return;
    item.bx_bar=self;
    button.enabled=back || item.enabled;
    button.accessibilityIdentifier=item.accessibilityIdentifier ?: (back?@"navigation.back":
        button==_left?@"navigation.left":@"navigation.right");
    button.accessibilityLabel=back?@"Back":item.title;
    button.titleLabel.font=item.style==UIBarButtonItemStyleDone ? [UIFont boldSystemFontOfSize:16] :
        [UIFont systemFontOfSize:16];
    [button setTitle:back?@"< Back":item.title forState:UIControlStateNormal];
}
- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w=self.bounds.size.width,h=self.bounds.size.height,side=w*.26;
    if (side>96) side=96;
    _separator.frame=CGRectMake(0,h-1,w,1);
    _title.frame=CGRectMake(side,0,w-2*side,h);
    _left.frame=CGRectMake(0,0,side,h);
    _right.frame=CGRectMake(w-side,0,side,h);
    UINavigationItem *item=self.topItem;
    _title.text=item.title;
    [self bx_show:item.leftBarButtonItem button:_left back:self.backItem && !item.leftBarButtonItem && !item.hidesBackButton];
    [self bx_show:item.rightBarButtonItem button:_right back:NO];
}
@end

@implementation UINavigationController {
    NSArray *_stack;
    UIView *_content;
    UINavigationBar *_bar;
    BOOL _changing;
}
- (instancetype)init { if ((self=[super init])) _stack=@[]; return self; }
- (instancetype)initWithRootViewController:(UIViewController *)root {
    if ((self=[self init]) && root) self.viewControllers=@[root];
    return self;
}
- (NSArray *)viewControllers { return _stack; }
- (UIViewController *)topViewController { return _stack.lastObject; }
- (UIViewController *)visibleViewController {
    UIViewController *shown=self.presentedViewController;
    if (!shown) return self.topViewController;
    while (shown.presentedViewController) shown=shown.presentedViewController;
    return shown;
}
- (UINavigationBar *)navigationBar {
    if (!_bar) {
        _bar=[UINavigationBar new];
        _bar.bx_navigation=self;
        [_bar bx_refresh];
    }
    return _bar;
}
- (void)setNavigationBarHidden:(BOOL)hidden {
    _navigationBarHidden=hidden;
    _bar.hidden=hidden;
    [self.viewIfLoaded setNeedsLayout];
}
- (void)setNavigationBarHidden:(BOOL)hidden animated:(BOOL)animated {
    (void)animated;
    self.navigationBarHidden=hidden;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    _content=[UIView new];
    _content.clipsToBounds=YES;
    [self.view addSubview:_content];
    [self.view addSubview:self.navigationBar];
    _bar.hidden=_navigationBarHidden;
    [_content addSubview:self.topViewController.view];
}
- (void)viewWillLayoutSubviews {
    [super viewWillLayoutSubviews];
    CGRect bounds=self.view.bounds;
    CGFloat h=_navigationBarHidden?0:bounds.size.height<44?bounds.size.height:44;
    _bar.frame=CGRectMake(0,0,bounds.size.width,h);
    _content.frame=CGRectMake(0,h,bounds.size.width,bounds.size.height-h);
    self.topViewController.view.frame=_content.bounds;
}
- (void)bx_willShow:(UIViewController *)vc animated:(BOOL)animated {
    if (vc && [_delegate respondsToSelector:@selector(navigationController:willShowViewController:animated:)])
        [_delegate navigationController:self willShowViewController:vc animated:animated];
}
- (void)bx_didShow:(UIViewController *)vc animated:(BOOL)animated {
    if (vc && [_delegate respondsToSelector:@selector(navigationController:didShowViewController:animated:)])
        [_delegate navigationController:self didShowViewController:vc animated:animated];
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self bx_willShow:self.topViewController animated:animated];
}
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    [self bx_didShow:self.topViewController animated:animated];
}
- (void)setViewControllers:(NSArray *)controllers { [self setViewControllers:controllers animated:NO]; }
- (void)setViewControllers:(NSArray *)controllers animated:(BOOL)animated {
    if (!controllers || _changing) return;
    NSArray *next=[controllers copy], *prior=_stack;
    NSUInteger i=0;
    for (UIViewController *child in next) {
        if (![child isKindOfClass:UIViewController.class] || child==self ||
            [next indexOfObjectIdenticalTo:child]!=i++ ||
            (child.parentViewController && child.parentViewController!=self) ||
            (!child.parentViewController && (child.presentingViewController || child.viewIfLoaded.window)))
            [NSException raise:@"NSInvalidArgumentException" format:@"Invalid navigation stack"];
        for (UIViewController *p=self.parentViewController; p; p=p.parentViewController)
            if (p==child) [NSException raise:@"NSInvalidArgumentException" format:@"Navigation cycle"];
    }
    UIViewController *old=prior.lastObject,*top=next.lastObject;
    UIWindow *window=self.viewIfLoaded.window;
    BOOL showing=old!=top && window && !window.hidden;
    _changing=YES;
    @try {
        for (UIViewController *child in prior)
            if ([next indexOfObjectIdenticalTo:child]==NSNotFound) [child bx_willRemove];
        for (UIViewController *child in next)
            if (child.parentViewController!=self) [self addChildViewController:child];
        _stack=next;
        if (showing) {
            [self bx_willShow:top animated:animated];
            [old beginAppearanceTransition:NO animated:animated];
            [top beginAppearanceTransition:YES animated:animated];
        }
        [_bar bx_refresh];
        if (old!=top && self.isViewLoaded) {
            [old.viewIfLoaded removeFromSuperview];
            [_content addSubview:top.view];
            [self.view setNeedsLayout];
            [self.view layoutIfNeeded];
        }
        if (showing) [old endAppearanceTransition];
        for (UIViewController *child in prior)
            if ([next indexOfObjectIdenticalTo:child]==NSNotFound) [child removeFromParentViewController];
        for (UIViewController *child in next)
            if ([prior indexOfObjectIdenticalTo:child]==NSNotFound) [child didMoveToParentViewController:self];
        if (showing) [top endAppearanceTransition];
    } @finally { _changing=NO; }
    if (showing) [self bx_didShow:top animated:animated];
}
- (void)pushViewController:(UIViewController *)child animated:(BOOL)animated {
    if (child) [self setViewControllers:[_stack arrayByAddingObject:child] animated:animated];
}
- (UIViewController *)popViewControllerAnimated:(BOOL)animated {
    if (_stack.count<2 || _changing) return nil;
    UIViewController *popped=self.topViewController;
    [self setViewControllers:[_stack subarrayWithRange:NSMakeRange(0,_stack.count-1)] animated:animated];
    return popped;
}
- (NSArray *)popToRootViewControllerAnimated:(BOOL)animated {
    return [self popToViewController:_stack.firstObject animated:animated];
}
- (NSArray *)popToViewController:(UIViewController *)controller animated:(BOOL)animated {
    NSUInteger i=[_stack indexOfObjectIdenticalTo:controller];
    if (_changing || i==NSNotFound || i+1==_stack.count) return nil;
    NSArray *removed=[_stack subarrayWithRange:NSMakeRange(i+1,_stack.count-i-1)];
    [self setViewControllers:[_stack subarrayWithRange:NSMakeRange(0,i+1)] animated:animated];
    return removed;
}
@end
