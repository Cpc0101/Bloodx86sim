#include "ui_internal.h"

const UIEdgeInsets UIEdgeInsetsZero={0};
static __weak UIResponder *focus;
UIResponder *bx_first_responder(void) { return focus; }

@implementation UIResponder
- (BOOL)canBecomeFirstResponder { return NO; }
- (BOOL)canResignFirstResponder { return YES; }
- (BOOL)isFirstResponder { return focus==self; }
- (BOOL)becomeFirstResponder {
    if (focus==self) return YES;
    if (!self.canBecomeFirstResponder) return NO;
    UIResponder *old=focus;
    if (old && ![old resignFirstResponder]) return NO;
    if (focus && focus!=self) return NO;
    focus=self;
    return YES;
}
- (void)bx_didResign {}
- (BOOL)bx_resign:(BOOL)force {
    if (focus!=self) return YES;
    if (!force && !self.canResignFirstResponder) return NO;
    if (focus==self) {
        focus=nil;
        [self bx_didResign];
    }
    return YES;
}
- (BOOL)resignFirstResponder { return [self bx_resign:NO]; }
- (UIResponder *)nextResponder { return nil; }
@end

@implementation UIView {
    NSMutableArray *_children;
    __weak UIView *_parent;
    __weak UIViewController *_controller;
    BOOL _layout;
}
- (instancetype)init { return [self initWithFrame:CGRectZero]; }
- (instancetype)initWithFrame:(CGRect)r {
    if ((self=[super init])) {
        _frame=r;
        _bounds=(CGRect){CGPointZero,r.size};
        _layout=YES;
        _alpha=1;
        _userInteractionEnabled=YES;
    }
    return self;
}
- (void)setFrame:(CGRect)frame {
    if (CGRectEqualToRect(frame,_frame)) return;
    _frame=frame;
    _bounds.size=frame.size;
    [self setNeedsLayout];
}
- (void)setBounds:(CGRect)r {
    if (CGRectEqualToRect(r,_bounds)) return;
    CGPoint p=self.center;
    _bounds=r;
    _frame=CGRectMake(p.x-r.size.width/2,p.y-r.size.height/2,r.size.width,r.size.height);
    [self setNeedsLayout];
}
- (CGPoint)center { return CGPointMake(CGRectGetMidX(_frame),CGRectGetMidY(_frame)); }
- (void)setCenter:(CGPoint)p {
    self.frame=CGRectMake(p.x-_frame.size.width/2,p.y-_frame.size.height/2,_frame.size.width,_frame.size.height);
}
- (void)setHidden:(BOOL)flag {
    if (_hidden==flag) return;
    _hidden=flag;
    if (flag && focus) [self endEditing:YES];
    [self setNeedsDisplay];
}
- (void)setAlpha:(double)a { if (_alpha!=a) { _alpha=a; [self setNeedsDisplay]; } }
- (void)setContentMode:(UIViewContentMode)mode {
    if (mode!=_contentMode) { _contentMode=mode; [self setNeedsDisplay]; }
}
- (void)setClipsToBounds:(BOOL)b { if (_clipsToBounds!=b) { _clipsToBounds=b; [self setNeedsDisplay]; } }
- (void)setBackgroundColor:(UIColor *)c { if (_backgroundColor!=c) { _backgroundColor=c; [self setNeedsDisplay]; } }
- (void)setTintColor:(UIColor *)c { if (_tintColor!=c) { _tintColor=c; [self setNeedsDisplay]; } }
- (UIColor *)tintColor { return _tintColor ?: self.superview.tintColor ?: UIColor.systemBlueColor; }
@synthesize tintColor=_tintColor;
- (UIEdgeInsets)safeAreaInsets { return UIEdgeInsetsZero; }
- (NSArray *)subviews { return [_children copy] ?: @[]; }
- (UIView *)superview { return _parent; }
- (void)bx_setController:(UIViewController *)owner { _controller=owner; }
- (UIResponder *)nextResponder { return _controller ?: (UIResponder *)_parent; }
- (UIWindow *)window { return self.superview.window; }
- (BOOL)isDescendantOfView:(UIView *)view {
    for (UIView *node=self; node; node=node.superview) if (node==view) return YES;
    return NO;
}
- (void)willMoveToSuperview:(UIView *)view { (void)view; }
- (void)didMoveToSuperview {}
- (void)didAddSubview:(UIView *)child { (void)child; }
- (void)willRemoveSubview:(UIView *)child { (void)child; }
- (void)insertSubview:(UIView *)child atIndex:(NSInteger)index {
    if (!child || index<0 || (NSUInteger)index>_children.count || [self isDescendantOfView:child]) return;
    if (child.superview==self) {
        NSUInteger old=[_children indexOfObjectIdenticalTo:child];
        if ((NSUInteger)index==_children.count) --index;
        if ((NSUInteger)index==old || old==NSNotFound) return;
        [_children removeObjectAtIndex:old];
        [_children insertObject:child atIndex:index];
    } else {
        [child removeFromSuperview];
        if (child.superview) return;
        [child willMoveToSuperview:self];
        if (child.superview || [self isDescendantOfView:child]) return;
        if (!_children) _children=[NSMutableArray array];
        if ((NSUInteger)index>_children.count) index=_children.count;
        [_children insertObject:child atIndex:index];
        child->_parent=self;
        [child didMoveToSuperview];
        [self didAddSubview:child];
    }
    [self setNeedsLayout];
}
- (void)addSubview:(UIView *)child { [self insertSubview:child atIndex:_children.count]; }
- (void)bx_insert:(UIView *)child beside:(UIView *)sibling above:(BOOL)above {
    if (child==sibling || sibling.superview!=self) return;
    NSUInteger index=[_children indexOfObjectIdenticalTo:sibling];
    if (child.superview==self && [_children indexOfObjectIdenticalTo:child]<index) --index;
    [self insertSubview:child atIndex:index+above];
}
- (void)insertSubview:(UIView *)child aboveSubview:(UIView *)other { [self bx_insert:child beside:other above:YES]; }
- (void)insertSubview:(UIView *)child belowSubview:(UIView *)other { [self bx_insert:child beside:other above:NO]; }
- (void)exchangeSubviewAtIndex:(NSInteger)i withSubviewAtIndex:(NSInteger)j {
    [_children exchangeObjectAtIndex:i withObjectAtIndex:j];
    [self setNeedsDisplay];
}
- (void)sendSubviewToBack:(UIView *)child { if (child.superview==self) [self insertSubview:child atIndex:0]; }
- (BOOL)endEditing:(BOOL)force {
    UIResponder *current=focus;
    if ([current isKindOfClass:UIView.class] && [(UIView *)current isDescendantOfView:self])
        return [current bx_resign:force];
    return YES;
}
- (void)removeFromSuperview {
    UIView *parent=_parent;
    if (!parent) return;
    if (focus) [self endEditing:YES];
    if (_parent!=parent) return;
    [parent willRemoveSubview:self];
    [self willMoveToSuperview:nil];
    if (_parent!=parent) return;
    UIView *child=self;
    _parent=nil;
    [parent->_children removeObjectIdenticalTo:child];
    [child didMoveToSuperview];
    [parent setNeedsLayout];
}
- (void)bringSubviewToFront:(UIView *)view { if (view.superview==self) [self addSubview:view]; }
- (UIView *)viewWithTag:(NSInteger)tag {
    if (_tag==tag) return self;
    for (UIView *child in _children) {
        UIView *found=[child viewWithTag:tag];
        if (found) return found;
    }
    return nil;
}
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent *)event { (void)event; return CGRectContainsPoint(_bounds,p); }
- (CGPoint)convertPoint:(CGPoint)p fromView:(UIView *)view {
    for (UIView *v=view;v;v=v.superview) {
        p.x+=v.frame.origin.x-v.bounds.origin.x;
        p.y+=v.frame.origin.y-v.bounds.origin.y;
    }
    for (UIView *v=self;v;v=v.superview) {
        p.x+=v.bounds.origin.x-v.frame.origin.x;
        p.y+=v.bounds.origin.y-v.frame.origin.y;
    }
    return p;
}
- (CGPoint)convertPoint:(CGPoint)p toView:(UIView *)view {
    if (view) return [view convertPoint:p fromView:self];
    for (UIView *v=self;v;v=v.superview) {
        p.x+=v.frame.origin.x-v.bounds.origin.x;
        p.y+=v.frame.origin.y-v.bounds.origin.y;
    }
    return p;
}
- (CGRect)convertRect:(CGRect)r fromView:(UIView *)view {
    return (CGRect){[self convertPoint:r.origin fromView:view],r.size};
}
- (CGRect)convertRect:(CGRect)r toView:(UIView *)view {
    return (CGRect){[self convertPoint:r.origin toView:view],r.size};
}
- (UIView *)hitTest:(CGPoint)p withEvent:(UIEvent *)event {
    if (_hidden || _alpha<=0.01 || !_userInteractionEnabled || ![self pointInside:p withEvent:event]) return nil;
    for (NSUInteger i=_children.count; i; --i) {
        UIView *v=_children[i-1];
        CGPoint q=CGPointMake(p.x-v.frame.origin.x+v.bounds.origin.x,p.y-v.frame.origin.y+v.bounds.origin.y);
        UIView *hit=[v hitTest:q withEvent:event];
        if (hit) return hit;
    }
    return self;
}
- (void)setNeedsDisplay { [self setNeedsDisplayInRect:_bounds]; }
- (void)setNeedsDisplayInRect:(CGRect)rect {
    rect=CGRectIntersection(rect,_bounds);
    for (UIView *node=self; node; node=node.superview) {
        if (node.clipsToBounds) rect=CGRectIntersection(rect,node.bounds);
        if (CGRectIsEmpty(rect)) return;
        CGPoint frame=node.frame.origin, origin=node.bounds.origin;
        rect=CGRectOffset(rect,frame.x-origin.x,frame.y-origin.y);
        if ([node isKindOfClass:UIWindow.class]) { bx_request_rect(rect); return; }
    }
}
- (void)setNeedsLayout {
    _layout=YES;
    if (self.window) bx_request_frame();
}
- (void)layoutIfNeeded {
    UIViewController *owner=_layout ? _controller : nil;
    if (_layout) {
        _layout=NO;
        [owner viewWillLayoutSubviews];
        [self layoutSubviews];
    }
    // A child may remove itself from its controller during layout.
    for (UIView *child in [_children copy]) if (child.superview==self) [child layoutIfNeeded];
    [owner viewDidLayoutSubviews];
}
- (void)layoutSubviews {}
- (void)drawRect:(CGRect)rect { (void)rect; }
- (CGSize)sizeThatFits:(CGSize)size { (void)size; return _bounds.size; }
- (void)sizeToFit { self.frame=(CGRect){_frame.origin,[self sizeThatFits:_bounds.size]}; }
- (void)bx_render:(CGContextRef)c alpha:(CGFloat)a depth:(unsigned)depth {
    if (_hidden || !(_alpha>0) || depth>64) return;
    CGContextSaveGState(c);
    CGContextTranslateCTM(c,_frame.origin.x-_bounds.origin.x,_frame.origin.y-_bounds.origin.y);
    a*=_alpha;
    CGContextSetAlpha(c,a);
    if (_clipsToBounds) CGContextClipToRect(c,_bounds);
    CGRect dirty=CGRectIntersection(_bounds,CGContextGetClipBoundingBox(c));
    if (!CGRectIsEmpty(dirty) && _backgroundColor) {
        CGContextSetFillColorWithColor(c,_backgroundColor.CGColor);
        CGContextFillRect(c,_bounds);
    }
    if (!CGRectIsEmpty(dirty)) {
        CGContextSaveGState(c);
        CGContextClipToRect(c,_bounds);
        CGContextBeginPath(c);
        [self drawRect:dirty];
        CGContextRestoreGState(c);
    }
    for (UIView *v in _children) [v bx_render:c alpha:a depth:depth+1];
    if ([self isKindOfClass:UIScrollView.class]) [(UIScrollView *)self bx_indicators];
    CGContextRestoreGState(c);
}
- (void)bx_elements:(NSMutableArray *)elements origin:(CGPoint)p clip:(CGRect)clip depth:(unsigned)depth {
    if (_hidden || !(_alpha>0.01) || depth>64 || elements.count>=1024) return;
    p.x+=_frame.origin.x;
    p.y+=_frame.origin.y;
    CGRect visible=CGRectIntersection((CGRect){p,_frame.size},clip);
    if (_clipsToBounds) {
        if (CGRectIsEmpty(visible)) return;
        clip=visible;
    }
    BOOL control=[self isKindOfClass:UIControl.class];
    BOOL button=[self isKindOfClass:UIButton.class];
    BOOL label=[self isKindOfClass:UILabel.class];
    UISwitch *toggle=[self isKindOfClass:UISwitch.class] ? (UISwitch *)self : nil;
    UISlider *slider=[self isKindOfClass:UISlider.class] ? (UISlider *)self : nil;
    UIScrollView *scroll=[self isKindOfClass:UIScrollView.class] ? (UIScrollView *)self : nil;
    UITextField *field=[self isKindOfClass:UITextField.class] ? (UITextField *)self : nil;
    NSString *text=field ? [field bx_value] : button ? [(UIButton *)self currentTitle] : label ? [(UILabel *)self text] : nil;
    if (!CGRectIsEmpty(visible) && (control || scroll || text || _accessibilityIdentifier || _accessibilityLabel)) {
        NSString *kind=button ? @"button" : control ? @"control" : label ? @"text" : @"view";
        if (field) kind=field.secureTextEntry ? @"secureTextField" : @"textField";
        if (toggle) kind=@"switch";
        if (slider) kind=@"slider";
        if (scroll) kind=@"scrollView";
        NSMutableDictionary *item=[NSMutableDictionary dictionary];
        item[@"role"]=kind;
        item[@"id"]=_accessibilityIdentifier ?: @"";
        item[@"label"]=_accessibilityLabel ?: field.placeholder ?: text ?: @"";
        item[@"text"]=text ?: @"";
        item[@"focused"]=@((BOOL)(field && field.editing));
        item[@"enabled"]=@((BOOL)(!control || [(UIControl *)self isEnabled]));
        item[@"selected"]=@((BOOL)(control && [(UIControl *)self isSelected]));
        item[@"frame"]=@[@(p.x),@(p.y),@(_frame.size.width),@(_frame.size.height)];
        if (!CGRectEqualToRect((CGRect){p,_frame.size},visible))
            item[@"visibleFrame"]=@[@(visible.origin.x),@(visible.origin.y),@(visible.size.width),@(visible.size.height)];
        if (toggle) item[@"value"]=toggle.on?@"1":@"0";
        if (slider) {
            item[@"value"]=@((double)slider.value);
            item[@"position"]=@([slider bx_position]);
        }
        if (scroll) {
            item[@"offset"]=@[@(_bounds.origin.x),@(_bounds.origin.y)];
            item[@"contentSize"]=@[@(scroll.contentSize.width),@(scroll.contentSize.height)];
            item[@"enabled"]=@(scroll.scrollEnabled);
        }
        if (_accessibilityValue && !field.secureTextEntry) item[@"value"]=_accessibilityValue;
        [elements addObject:item];
    }
    p.x-=_bounds.origin.x;
    p.y-=_bounds.origin.y;
    for (UIView *v in _children) {
        if (button && v==[(UIButton *)self titleLabel]) continue;
        [v bx_elements:elements origin:p clip:clip depth:depth+1];
    }
}
@end

@interface BXTarget : NSObject
@property(nonatomic,weak) id target;
@property(nonatomic) SEL action;
@property(nonatomic) UIControlEvents mask;
@property(nonatomic) BOOL chain;
@end
@implementation BXTarget
@end

@implementation UIControl {
    NSMutableArray *_targets;
}
- (instancetype)initWithFrame:(CGRect)r {
    if ((self=[super initWithFrame:r])) _enabled=YES;
    return self;
}
- (void)setEnabled:(BOOL)v { if (v!=_enabled) { _enabled=v; [self setNeedsLayout]; } }
- (void)setSelected:(BOOL)v { if (v!=_selected) { _selected=v; [self setNeedsLayout]; } }
- (void)setHighlighted:(BOOL)v { if (v!=_highlighted) { _highlighted=v; [self setNeedsLayout]; } }
- (UIControlState)state {
    return (_enabled?0:UIControlStateDisabled)|(_selected?UIControlStateSelected:0)|(_highlighted?UIControlStateHighlighted:0);
}
- (void)addTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)events {
    if (!action || !events) return;
    if (!_targets) _targets=[NSMutableArray array];
    for (BXTarget *t in _targets) {
        if (t.target==target && t.action==action && t.chain==!target) { t.mask|=events; return; }
    }
    BXTarget *t=[BXTarget new];
    t.target=target; t.chain=!target; t.action=action; t.mask=events;
    [_targets addObject:t];
}
- (void)removeTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)events {
    for (NSUInteger i=_targets.count; i; --i) {
        BXTarget *t=_targets[i-1];
        if ((!target || t.target==target) && (!action || t.action==action)) {
            t.mask&=~events;
            if (!t.mask) [_targets removeObjectAtIndex:i-1];
        }
    }
}
- (void)sendActionsForControlEvents:(UIControlEvents)events {
    NSMutableArray *matches=[NSMutableArray array];
    for (BXTarget *t in _targets) if (t.mask&events) [matches addObject:t];
    for (BXTarget *t in matches) {
        id target=t.target;
        if (target || t.chain)
            [UIApplication.sharedApplication sendAction:t.action to:target from:self forEvent:nil];
    }
}
@end

@implementation UIButton {
    NSString *_titles[8];
    UIColor *_colors[8];
}
+ (instancetype)buttonWithType:(UIButtonType)type {
    UIButton *b=[self new];
    if (type==UIButtonTypeSystem) b.tintColor=UIColor.systemBlueColor;
    return b;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        _titleLabel=[[UILabel alloc] initWithFrame:self.bounds];
        _titleLabel.textAlignment=NSTextAlignmentCenter;
        [self addSubview:_titleLabel];
    }
    return self;
}
- (void)setTitle:(NSString *)title forState:(UIControlState)state {
    if (state<8) { _titles[state]=[title copy]; [self setNeedsLayout]; }
}
- (void)setTitleColor:(UIColor *)color forState:(UIControlState)state {
    if (state<8) { _colors[state]=color; [self setNeedsLayout]; }
}
- (NSString *)titleForState:(UIControlState)state { return state<8 ? _titles[state] : nil; }
- (NSString *)currentTitle { return _titles[self.state] ?: _titles[0]; }
- (void)layoutSubviews {
    [super layoutSubviews];
    _titleLabel.frame=self.bounds;
    _titleLabel.text=self.currentTitle;
    _titleLabel.textColor=_colors[self.state] ?: _colors[0] ?: self.tintColor;
    _titleLabel.alpha=self.enabled ? (self.highlighted?0.65:1) : 0.35;
}
@end
