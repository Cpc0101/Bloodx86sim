// Interactive controls share the same input path for taps, swipes and hosted tests.
#include "ui_internal.h"

static double smaller(double a,double b) { return a<b?a:b; }
static double larger(double a,double b) { return a>b?a:b; }
static double clamp(double x,double lo,double hi) { return larger(lo,smaller(x,hi)); }
static void capsule(CGRect rect,UIColor *color) {
    if (CGRectIsEmpty(rect)) return;
    [color setFill];
    [[UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:rect.size.height/2] fill];
}
static void thumb(CGRect rect,UIColor *color) {
    CGContextRef c=UIGraphicsGetCurrentContext();
    CGContextSetRGBFillColor(c,0,0,0,0.16);
    CGContextFillEllipseInRect(c,CGRectOffset(CGRectInset(rect,-1,-1),0,1));
    [color setFill];
    CGContextFillEllipseInRect(c,rect);
}

@implementation UISwitch
- (instancetype)initWithFrame:(CGRect)r {
    if (r.size.width<=0 || r.size.height<=0) r.size=CGSizeMake(51,31);
    if ((self=[super initWithFrame:r])) {
        _onTintColor=[UIColor colorWithRed:.18 green:.78 blue:.37 alpha:1];
        _thumbTintColor=UIColor.whiteColor;
    }
    return self;
}
- (CGSize)sizeThatFits:(CGSize)s { (void)s; return CGSizeMake(51,31); }
- (void)setOnTintColor:(UIColor *)v { _onTintColor=v; [self setNeedsDisplay]; }
- (void)setThumbTintColor:(UIColor *)v { _thumbTintColor=v; [self setNeedsDisplay]; }
- (void)setOn:(BOOL)v { if (_on!=v) { _on=v; [self setNeedsDisplay]; } }
- (void)setOn:(BOOL)v animated:(BOOL)animated { (void)animated; self.on=v; }
- (void)bx_setOn:(BOOL)v {
    if (self.enabled && v!=_on) {
        self.on=v;
        [self sendActionsForControlEvents:UIControlEventValueChanged];
    }
}
- (void)drawRect:(CGRect)rect {
    (void)rect;
    CGRect b=self.bounds;
    double w=smaller(51,b.size.width),h=smaller(smaller(w,31),b.size.height);
    if (h<=4) return;
    CGRect r=CGRectMake(CGRectGetMidX(b)-w/2,CGRectGetMidY(b)-h/2,w,h);
    if (!self.enabled) CGContextSetAlpha(UIGraphicsGetCurrentContext(),.45);
    capsule(r,_on?(_onTintColor ?: self.tintColor):[UIColor colorWithWhite:.78 alpha:1]);
    r.origin.x+=_on?w-h:0;
    r.size.width=h;
    thumb(CGRectInset(r,2,2),_thumbTintColor ?: UIColor.whiteColor);
}
@end

@implementation UISlider
- (instancetype)initWithFrame:(CGRect)r {
    if ((self=[super initWithFrame:r])) {
        _maximumValue=1;
        _continuous=YES;
        _maximumTrackTintColor=[UIColor colorWithWhite:.82 alpha:1];
        _thumbTintColor=UIColor.whiteColor;
    }
    return self;
}
- (CGSize)sizeThatFits:(CGSize)s { return CGSizeMake(s.width>0?s.width:118,31); }
- (void)setMinimumTrackTintColor:(UIColor *)v { _minimumTrackTintColor=v; [self setNeedsDisplay]; }
- (void)setMaximumTrackTintColor:(UIColor *)v { _maximumTrackTintColor=v; [self setNeedsDisplay]; }
- (void)setThumbTintColor:(UIColor *)v { _thumbTintColor=v; [self setNeedsDisplay]; }
- (void)setMinimumValue:(float)v {
    if (!__builtin_isfinite(v)) return;
    _minimumValue=v;
    if (_maximumValue<v) _maximumValue=v;
    self.value=_value;
    [self setNeedsDisplay];
}
- (void)setMaximumValue:(float)v {
    if (!__builtin_isfinite(v)) return;
    _maximumValue=v;
    if (_minimumValue>v) _minimumValue=v;
    self.value=_value;
    [self setNeedsDisplay];
}
- (void)setValue:(float)v {
    if (!__builtin_isfinite(v)) return;
    v=clamp(v,_minimumValue,_maximumValue);
    if (_value!=v) { _value=v; [self setNeedsDisplay]; }
}
- (void)setValue:(float)v animated:(BOOL)animated { (void)animated; self.value=v; }
- (double)bx_ratio:(float)value {
    double range=(double)_maximumValue-_minimumValue;
    return range>0 ? clamp(((double)value-_minimumValue)/range,0,1) : 0;
}
- (double)bx_position { return [self bx_ratio:_value]; }
- (CGRect)trackRectForBounds:(CGRect)b {
    return CGRectMake(b.origin.x+2,CGRectGetMidY(b)-2,larger(0,b.size.width-4),4);
}
- (CGRect)thumbRectForBounds:(CGRect)b trackRect:(CGRect)t value:(float)v {
    double d=smaller(26,smaller(t.size.width,b.size.height));
    return CGRectMake(t.origin.x+(t.size.width-d)*[self bx_ratio:v],CGRectGetMidY(t)-d/2,d,d);
}
- (void)bx_adjust:(double)position {
    if (!self.enabled || !(position>=0 && position<=1)) return;
    float old=_value;
    self.value=(double)_minimumValue+position*((double)_maximumValue-_minimumValue);
    if (_value!=old) [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)bx_trackFrom:(CGPoint)from to:(CGPoint)to {
    CGRect t=[self trackRectForBounds:self.bounds];
    double d=[self thumbRectForBounds:self.bounds trackRect:t value:_value].size.width;
    if (t.size.width<=d) return;
    unsigned steps=_continuous && from.x!=to.x ? 8 : 1;
    for (unsigned i=1;i<=steps && self.enabled && self.window;++i) {
        double x=from.x+(to.x-from.x)*i/steps;
        [self bx_adjust:clamp((x-t.origin.x-d/2)/(t.size.width-d),0,1)];
    }
}
- (void)drawRect:(CGRect)r {
    (void)r;
    CGRect t=[self trackRectForBounds:self.bounds];
    CGRect circle=[self thumbRectForBounds:self.bounds trackRect:t value:_value];
    if (!self.enabled) CGContextSetAlpha(UIGraphicsGetCurrentContext(),.45);
    capsule(t,_maximumTrackTintColor ?: [UIColor colorWithWhite:.82 alpha:1]);
    t.size.width=CGRectGetMidX(circle)-t.origin.x;
    capsule(t,_minimumTrackTintColor ?: self.tintColor);
    thumb(circle,_thumbTintColor ?: UIColor.whiteColor);
}
@end

static double page(double old,double delta,double size,double start) {
    if (size<=0 || delta==0) return old;
    double current=__builtin_floor((old+start)/size+.5);
    return (current+(delta>0?1:-1))*size-start;
}
static double reveal(double origin,double size,double start,double end,double low,double high) {
    if (start<origin+low) return start-low;
    if (end>origin+size-high) return larger(end-size+high,start-low);
    return origin;
}
@implementation UIScrollView {
    BOOL _inDrag;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) {
        self.clipsToBounds=YES;
        _scrollEnabled=YES;
        _showsHorizontalScrollIndicator=_showsVerticalScrollIndicator=YES;
    }
    return self;
}
- (BOOL)isTracking { return _inDrag; }
- (BOOL)isDragging { return _inDrag; }
- (BOOL)isDecelerating { return NO; }
- (UIEdgeInsets)adjustedContentInset { return _contentInset; }
- (CGPoint)contentOffset { return self.bounds.origin; }
- (CGPoint)bx_limit:(CGPoint)p {
    CGSize s=self.bounds.size;
    UIEdgeInsets e=self.adjustedContentInset;
    return CGPointMake(clamp(p.x,-e.left,_contentSize.width+e.right-s.width),
                       clamp(p.y,-e.top,_contentSize.height+e.bottom-s.height));
}
- (void)setContentSize:(CGSize)s {
    if (!__builtin_isfinite(s.width) || !__builtin_isfinite(s.height)) return;
    s.width=larger(s.width,0);
    s.height=larger(s.height,0);
    if (_contentSize.width==s.width && _contentSize.height==s.height) return;
    _contentSize=s;
    self.contentOffset=[self bx_limit:self.contentOffset];
    [self setNeedsDisplay];
}
- (void)setContentInset:(UIEdgeInsets)e {
    if (!__builtin_isfinite(e.left) || !__builtin_isfinite(e.right) ||
        !__builtin_isfinite(e.top) || !__builtin_isfinite(e.bottom)) return;
    CGPoint p=self.contentOffset;
    p.x+=_contentInset.left-e.left;
    p.y+=_contentInset.top-e.top;
    _contentInset=e;
    self.contentOffset=[self bx_limit:p];
    [self setNeedsDisplay];
}
- (void)setShowsVerticalScrollIndicator:(BOOL)b {
    if (b!=_showsVerticalScrollIndicator) { _showsVerticalScrollIndicator=b; [self setNeedsDisplay]; }
}
- (void)setShowsHorizontalScrollIndicator:(BOOL)b {
    if (b!=_showsHorizontalScrollIndicator) { _showsHorizontalScrollIndicator=b; [self setNeedsDisplay]; }
}
- (void)setContentOffset:(CGPoint)p {
    CGRect b=self.bounds;
    if (!__builtin_isfinite(p.x) || !__builtin_isfinite(p.y) || (b.origin.x==p.x && b.origin.y==p.y)) return;
    b.origin=p;
    self.bounds=b;
    id<UIScrollViewDelegate> d=_delegate;
    if ([d respondsToSelector:@selector(scrollViewDidScroll:)]) [d scrollViewDidScroll:self];
}
- (void)setContentOffset:(CGPoint)p animated:(BOOL)animated {
    self.contentOffset=p;
    id<UIScrollViewDelegate> d=_delegate;
    if (animated && [d respondsToSelector:@selector(scrollViewDidEndScrollingAnimation:)])
        [d scrollViewDidEndScrollingAnimation:self];
}
- (void)scrollRectToVisible:(CGRect)r animated:(BOOL)animated {
    if (CGRectIsEmpty(r)) return;
    CGRect b=self.bounds;
    UIEdgeInsets e=self.adjustedContentInset;
    double x=reveal(b.origin.x,b.size.width,CGRectGetMinX(r),CGRectGetMaxX(r),e.left,e.right);
    double y=reveal(b.origin.y,b.size.height,CGRectGetMinY(r),CGRectGetMaxY(r),e.top,e.bottom);
    [self setContentOffset:[self bx_limit:CGPointMake(x,y)] animated:animated];
}
- (BOOL)bx_dragBy:(CGPoint)delta {
    if (!_scrollEnabled || _inDrag) return NO;
    CGRect b=self.bounds;
    CGPoint p=CGPointMake(b.origin.x+delta.x,b.origin.y+delta.y);
    if (_pagingEnabled) {
        p.x=page(b.origin.x,delta.x,b.size.width,_contentInset.left);
        p.y=page(b.origin.y,delta.y,b.size.height,_contentInset.top);
    }
    p=[self bx_limit:p];
    if (p.x==b.origin.x && p.y==b.origin.y) return NO;
    _inDrag=YES;
    id<UIScrollViewDelegate> d=_delegate;
    if ([d respondsToSelector:@selector(scrollViewWillBeginDragging:)])
        [d scrollViewWillBeginDragging:self];
    if (_scrollEnabled && self.window) self.contentOffset=[self bx_limit:p];
    _inDrag=NO;
    d=_delegate;
    if ([d respondsToSelector:@selector(scrollViewDidEndDragging:willDecelerate:)])
        [d scrollViewDidEndDragging:self willDecelerate:NO];
    return YES;
}
- (void)bx_indicators {
    CGRect b=self.bounds;
    UIEdgeInsets e=self.adjustedContentInset;
    double h=_contentSize.height+e.top+e.bottom, w=_contentSize.width+e.left+e.right;
    double width=b.size.width, height=b.size.height;
    if (width<24 || height<24) return;
    CGContextRef c=UIGraphicsGetCurrentContext();
    CGContextSetRGBFillColor(c,.27,.29,.3,.47);
    if (_showsVerticalScrollIndicator && h>height) {
        double length=larger(12,(height-8)*height/h);
        double y=clamp((b.origin.y+e.top)/(h-height),0,1)*(height-8-length);
        CGContextFillRect(c,CGRectMake(CGRectGetMaxX(b)-5,b.origin.y+4+y,3,length));
    }
    if (_showsHorizontalScrollIndicator && w>width) {
        double length=larger(12,(width-8)*width/w);
        double x=clamp((b.origin.x+e.left)/(w-width),0,1)*(width-8-length);
        CGContextFillRect(c,CGRectMake(b.origin.x+4+x,CGRectGetMaxY(b)-5,length,3));
    }
}
@end
