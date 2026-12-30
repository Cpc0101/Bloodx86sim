#include "ui_internal.h"

enum op { MOVE, LINE, CURVE, CLOSE };
struct element { enum op op; CGPoint p,q,r; };
@implementation UIBezierPath {
    struct element *_items;
    unsigned _count, _capacity;
    CGRect _box;
    CGFloat _radius;
    BOOL _oval, _rect;
}
+ (instancetype)bezierPath { return [self new]; }
+ (instancetype)bezierPathWithRect:(CGRect)r { return [self bezierPathWithRoundedRect:r cornerRadius:0]; }
+ (instancetype)bezierPathWithRoundedRect:(CGRect)r cornerRadius:(CGFloat)radius {
    UIBezierPath *path=[self new];
    path->_rect=YES;
    path->_box=CGRectStandardize(r);
    double limit=path->_box.size.width<path->_box.size.height?path->_box.size.width/2:path->_box.size.height/2;
    path->_radius=radius>limit?limit:radius>0?radius:0;
    return path;
}
+ (instancetype)bezierPathWithOvalInRect:(CGRect)r {
    UIBezierPath *path=[self new];
    path->_box=CGRectStandardize(r);
    path->_oval=YES;
    return path;
}
- (instancetype)init {
    if ((self=[super init])) _lineWidth=1;
    return self;
}
- (void)dealloc { free(_items); }
- (void)append:(struct element)e {
    if (_count>=512) return;
    if (_capacity==_count) {
        unsigned capacity=_capacity?_capacity*2:8;
        void *p=realloc(_items,capacity*sizeof(*_items));
        if (!p) return;
        _items=p; _capacity=capacity;
    }
    _items[_count++]=e;
}
- (void)moveToPoint:(CGPoint)p { [self append:(struct element){.op=MOVE,.p=p}]; }
- (void)addLineToPoint:(CGPoint)p { [self append:(struct element){.op=LINE,.p=p}]; }
- (void)addCurveToPoint:(CGPoint)p controlPoint1:(CGPoint)q controlPoint2:(CGPoint)r {
    [self append:(struct element){CURVE,p,q,r}];
}
- (void)closePath { [self append:(struct element){.op=CLOSE}]; }
- (void)removeAllPoints { _count=0; _oval=_rect=NO; }
- (void)draw:(BOOL)stroke {
    CGContextRef c=UIGraphicsGetCurrentContext();
    if (!c) return;
    CGContextSaveGState(c);
    CGContextSetLineWidth(c,_lineWidth);
    if (_oval) {
        if (stroke) CGContextStrokeEllipseInRect(c,_box);
        else CGContextFillEllipseInRect(c,_box);
    }
    if (_rect && !stroke) bx_rounded_rect(c,_box,_radius);
    if (_rect && stroke) {
        if (!_radius) CGContextStrokeRect(c,_box);
        else {
            double x=_box.origin.x, y=_box.origin.y, w=CGRectGetMaxX(_box), h=CGRectGetMaxY(_box);
            double r=_radius, k=r*(1-0.5522847498);
            CGContextBeginPath(c);
            CGContextMoveToPoint(c,x+r,y);
            CGContextAddLineToPoint(c,w-r,y);
            CGContextAddCurveToPoint(c,w-k,y,w,y+k,w,y+r);
            CGContextAddLineToPoint(c,w,h-r);
            CGContextAddCurveToPoint(c,w,h-k,w-k,h,w-r,h);
            CGContextAddLineToPoint(c,x+r,h);
            CGContextAddCurveToPoint(c,x+k,h,x,h-k,x,h-r);
            CGContextAddLineToPoint(c,x,y+r);
            CGContextAddCurveToPoint(c,x,y+k,x+k,y,x+r,y);
            CGContextClosePath(c);
            CGContextStrokePath(c);
        }
    }
    if (_count) {
        CGContextBeginPath(c);
        for (unsigned i=0;i<_count;++i) {
            const struct element *e=_items+i;
            switch (e->op) {
            case MOVE: CGContextMoveToPoint(c,e->p.x,e->p.y); break;
            case LINE: CGContextAddLineToPoint(c,e->p.x,e->p.y); break;
            case CURVE: CGContextAddCurveToPoint(c,e->q.x,e->q.y,e->r.x,e->r.y,e->p.x,e->p.y); break;
            case CLOSE: CGContextClosePath(c); break;
            }
        }
        if (stroke) CGContextStrokePath(c); else CGContextFillPath(c);
    }
    CGContextRestoreGState(c);
}
- (void)stroke { [self draw:YES]; }
- (void)fill { [self draw:NO]; }
@end
