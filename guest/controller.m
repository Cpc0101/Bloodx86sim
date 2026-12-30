#include "ui_internal.h"

// A presentation is owned by the outermost controller in the visible
// containment tree. Only its frontmost full-screen view belongs to the window.
static UIViewController *container(UIViewController *v) {
    while (v.parentViewController) v=v.parentViewController;
    return v;
}
static UIViewController *front(UIViewController *v) {
    while (v.presentedViewController) v=v.presentedViewController;
    return v;
}

@implementation UIViewController {
    NSMutableArray *_children;
    __weak UIViewController *_presenter;
    UIViewController *_modal;
    UINavigationItem *_item;
    NSArray *_appearingChildren;
    BOOL _loading, _inAppearance, _appearing, _animated;
    BOOL _beingPresented, _beingDismissed, _movingFromParentViewController, _movingToParentViewController;
}
@synthesize view=_view;
@synthesize title=_title;
@synthesize parentViewController=_parentViewController;
@synthesize beingPresented=_beingPresented, beingDismissed=_beingDismissed;
@synthesize movingToParentViewController=_movingToParentViewController;
@synthesize movingFromParentViewController=_movingFromParentViewController;

- (void)setView:(UIView *)view {
    if (_view==view) return;
    UIView *old=_view;
    UIView *parent=old.superview;
    [old bx_setController:nil];
    _view=view;
    [view bx_setController:self];
    if (parent) {
        view.frame=old.frame;
        [parent insertSubview:view aboveSubview:old];
        [old removeFromSuperview];
    }
}
- (UIView *)view { [self loadViewIfNeeded]; return _view; }
- (UIView *)viewIfLoaded { return _view; }
- (BOOL)isViewLoaded { return _view!=nil; }
- (void)loadView { self.view=[[UIView alloc] initWithFrame:UIScreen.mainScreen.bounds]; }
- (void)loadViewIfNeeded {
    if (_view || _loading) return;
    _loading=YES;
    @try { [self loadView]; if (_view) [self viewDidLoad]; }
    @finally { _loading=NO; }
}
- (UIResponder *)nextResponder { return _view.superview ?: (UIResponder *)_parentViewController; }
- (void)viewDidLoad {}
- (void)viewWillAppear:(BOOL)animated { (void)animated; }
- (void)viewDidAppear:(BOOL)animated { (void)animated; }
- (void)viewWillDisappear:(BOOL)animated { (void)animated; }
- (void)viewDidDisappear:(BOOL)animated { (void)animated; }
- (void)viewWillLayoutSubviews {}
- (void)viewDidLayoutSubviews {}
- (void)setTitle:(NSString *)title { _title=[title copy]; _item.title=title; }
- (UINavigationItem *)navigationItem {
    if (!_item) _item=[[UINavigationItem alloc] initWithTitle:_title];
    return _item;
}
- (UINavigationController *)navigationController {
    for (UIViewController *v=_parentViewController; v; v=v.parentViewController)
        if ([v isKindOfClass:UINavigationController.class]) return (UINavigationController *)v;
    return nil;
}
- (NSArray *)childViewControllers { return [_children copy] ?: @[]; }
- (void)willMoveToParentViewController:(UIViewController *)parent { (void)parent; }
- (void)didMoveToParentViewController:(UIViewController *)parent {
    (void)parent;
    _movingToParentViewController=_movingFromParentViewController=NO;
}
- (void)addChildViewController:(UIViewController *)child {
    if (!child || child.parentViewController==self) return;
    for (UIViewController *v=self; v; v=v.parentViewController)
        if (v==child) [NSException raise:@"NSInvalidArgumentException" format:@"Controller containment cycle"];
    if (child.parentViewController || child.presentingViewController)
        [NSException raise:@"NSInvalidArgumentException" format:@"Controller is already attached"];
    if (!_children) _children=[NSMutableArray array];
    child->_movingToParentViewController=YES;
    [child willMoveToParentViewController:self];
    child->_parentViewController=self;
    [_children addObject:child];
}
- (void)bx_willRemove {
    _movingFromParentViewController=YES;
    [self willMoveToParentViewController:nil];
}
- (void)removeFromParentViewController {
    UIViewController *parent=_parentViewController;
    if (!parent) return;
    UIViewController *child=self;
    _parentViewController=nil;
    [parent->_children removeObjectIdenticalTo:child];
    [child didMoveToParentViewController:nil];
    _movingFromParentViewController=_movingToParentViewController=NO;
}
- (void)beginAppearanceTransition:(BOOL)appearing animated:(BOOL)animated {
    if (_inAppearance) return;
    _inAppearance=YES;
    _appearing=appearing;
    _animated=animated;
    if (appearing) {
        [self loadViewIfNeeded];
        [self viewWillAppear:animated];
    } else [self viewWillDisappear:animated];
    if (!_children.count) return;
    NSMutableArray *active=[NSMutableArray array];
    for (UIViewController *child in self.childViewControllers)
        if ([child.viewIfLoaded isDescendantOfView:_view]) [active addObject:child];
    _appearingChildren=active;
    for (UIViewController *child in active) [child beginAppearanceTransition:appearing animated:animated];
}
- (void)endAppearanceTransition {
    if (!_inAppearance) return;
    NSArray *active=_appearingChildren;
    _appearingChildren=nil;
    BOOL appearing=_appearing, animated=_animated;
    _inAppearance=NO;
    for (UIViewController *child in active) [child endAppearanceTransition];
    if (appearing) [self viewDidAppear:animated];
    else [self viewDidDisappear:animated];
}
- (UIViewController *)presentedViewController { return _modal ?: _parentViewController.presentedViewController; }
- (UIViewController *)presentingViewController { return _presenter ?: _parentViewController.presentingViewController; }
- (void)showViewController:(UIViewController *)controller sender:(id)sender {
    (void)sender;
    UINavigationController *nav=self.navigationController;
    if ([self isKindOfClass:UINavigationController.class]) nav=(UINavigationController *)self;
    if (nav) [nav pushViewController:controller animated:YES];
    else [self presentViewController:controller animated:YES completion:nil];
}
- (void)presentViewController:(UIViewController *)controller animated:(BOOL)animated completion:(void (^)(void))completion {
    UIViewController *owner=container(self);
    UIWindow *window=owner.viewIfLoaded.window;
    if (!window || owner->_modal || !controller || controller.parentViewController || controller->_presenter ||
        controller->_modal || controller.viewIfLoaded.window || owner->_inAppearance) return;
    for (UIViewController *p=owner; p; p=p.presentingViewController) if (p==controller) return;
    controller.view.frame=window.bounds;
    owner->_modal=controller;
    controller->_presenter=owner;
    controller->_beingPresented=YES;
    [owner beginAppearanceTransition:NO animated:animated];
    [controller beginAppearanceTransition:YES animated:animated];
    [owner.view removeFromSuperview];
    [window addSubview:controller.view];
    [window layoutIfNeeded];
    [owner endAppearanceTransition];
    [controller endAppearanceTransition];
    controller->_beingPresented=NO;
    if (completion) completion();
}
- (void)bx_detachPresentations {
    UIViewController *current=_modal;
    _modal=nil;
    while (current) {
        UIViewController *next=current->_modal;
        current->_modal=nil;
        current->_presenter=nil;
        current=next;
    }
}
- (void)dismissViewControllerAnimated:(BOOL)animated completion:(void (^)(void))completion {
    UIViewController *base=container(self);
    UIViewController *owner=base->_modal ? base : base->_presenter;
    if (!owner) return;
    UIViewController *shown=front(owner);
    UIWindow *window=shown.viewIfLoaded.window;
    if (!window || shown==owner || shown->_inAppearance) return;
    shown->_beingDismissed=YES;
    [shown beginAppearanceTransition:NO animated:animated];
    [owner beginAppearanceTransition:YES animated:animated];
    [shown.view removeFromSuperview];
    [owner bx_detachPresentations];
    owner.view.frame=window.bounds;
    [window addSubview:owner.view];
    [window layoutIfNeeded];
    [shown endAppearanceTransition];
    [owner endAppearanceTransition];
    shown->_beingDismissed=NO;
    if (completion) completion();
}
@end

@implementation UIWindow
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) self.hidden=YES;
    return self;
}
- (UIWindow *)window { return self; }
- (UIResponder *)nextResponder { return UIApplication.sharedApplication; }
- (BOOL)isKeyWindow { return UIApplication.sharedApplication.keyWindow==self; }
- (void)setRootViewController:(UIViewController *)root {
    if (root==_rootViewController || root.parentViewController || root.presentingViewController) return;
    BOOL visible=self.keyWindow && !self.hidden;
    UIViewController *old=front(_rootViewController);
    if (visible) [old beginAppearanceTransition:NO animated:NO];
    [old.viewIfLoaded removeFromSuperview];
    [_rootViewController bx_detachPresentations];
    if (visible) [old endAppearanceTransition];
    _rootViewController=root;
    root.view.frame=self.bounds;
    if (visible) [root beginAppearanceTransition:YES animated:NO];
    [self addSubview:root.view];
    if (visible) {
        [self layoutIfNeeded];
        [root endAppearanceTransition];
    }
}
- (void)makeKeyAndVisible {
    if (self.keyWindow && !self.hidden) return;
    UIWindow *prior=UIApplication.sharedApplication.keyWindow;
    UIViewController *old=prior && !prior.hidden ? front(prior.rootViewController) : nil;
    [old beginAppearanceTransition:NO animated:NO];
    bx_set_window(self);
    [old endAppearanceTransition];
    UIViewController *shown=front(_rootViewController);
    [shown beginAppearanceTransition:YES animated:NO];
    self.hidden=NO;
    [self layoutIfNeeded];
    [shown endAppearanceTransition];
    [self setNeedsDisplay];
}
- (void)layoutSubviews { [super layoutSubviews]; front(_rootViewController).view.frame=self.bounds; }
@end
