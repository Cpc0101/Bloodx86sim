#include <CoreGraphics/CoreGraphics.h>
const CGSize CGSizeZero = {0};
const CGPoint CGPointZero = {0};
const CGRect CGRectZero = {0};
const CGRect CGRectNull = {{__builtin_inf(), __builtin_inf()}, {0, 0}};
const CGAffineTransform CGAffineTransformIdentity = {1,0,0,1,0,0};
static double lo(double x, double y) { return x < y ? x : y; }
static double hi(double x, double y) { return x > y ? x : y; }

double CGRectGetMinX(CGRect r) { return r.origin.x + lo(0, r.size.width); }
double CGRectGetMinY(CGRect r) { return r.origin.y + lo(0, r.size.height); }
double CGRectGetMaxX(CGRect r) { return r.origin.x + hi(0, r.size.width); }
double CGRectGetMaxY(CGRect r) { return r.origin.y + hi(0, r.size.height); }
double CGRectGetMidX(CGRect r) { return r.origin.x + r.size.width / 2; }
double CGRectGetMidY(CGRect r) { return r.origin.y + r.size.height / 2; }
double CGRectGetWidth(CGRect r) { return __builtin_fabs(r.size.width); }
double CGRectGetHeight(CGRect r) { return __builtin_fabs(r.size.height); }
bool CGPointEqualToPoint(CGPoint p, CGPoint q) { return p.x == q.x && p.y == q.y; }
bool CGSizeEqualToSize(CGSize p, CGSize q) { return p.width == q.width && p.height == q.height; }
bool CGRectEqualToRect(CGRect r, CGRect s) {
    return CGPointEqualToPoint(r.origin,s.origin) && CGSizeEqualToSize(r.size,s.size);
}
bool CGRectIsNull(CGRect r) { return r.origin.x == __builtin_inf() && r.origin.y == __builtin_inf(); }
bool CGRectIsEmpty(CGRect r) {
    return !r.size.width || !r.size.height || !__builtin_isfinite(r.origin.x) ||
           !__builtin_isfinite(r.origin.y) || !__builtin_isfinite(r.size.width) ||
           !__builtin_isfinite(r.size.height);
}
CGRect CGRectStandardize(CGRect r) {
    return CGRectMake(CGRectGetMinX(r), CGRectGetMinY(r), CGRectGetWidth(r), CGRectGetHeight(r));
}
CGRect CGRectInset(CGRect r, double x, double y) {
    r = CGRectStandardize(r);
    if (r.size.width < 2*x || r.size.height < 2*y || CGRectIsNull(r)) return CGRectNull;
    return CGRectMake(r.origin.x+x, r.origin.y+y, r.size.width-2*x, r.size.height-2*y);
}
CGRect CGRectOffset(CGRect r, double x, double y) { r.origin.x+=x; r.origin.y+=y; return r; }
CGRect CGRectIntegral(CGRect r) {
    if (CGRectIsNull(r)) return r;
    double x = __builtin_floor(CGRectGetMinX(r)), y = __builtin_floor(CGRectGetMinY(r));
    return CGRectMake(x,y,__builtin_ceil(CGRectGetMaxX(r))-x,__builtin_ceil(CGRectGetMaxY(r))-y);
}
bool CGRectContainsPoint(CGRect r, CGPoint p) {
    return p.x >= CGRectGetMinX(r) && p.x < CGRectGetMaxX(r) &&
           p.y >= CGRectGetMinY(r) && p.y < CGRectGetMaxY(r);
}
bool CGRectContainsRect(CGRect r, CGRect s) {
    return CGRectGetMinX(r) <= CGRectGetMinX(s) && CGRectGetMinY(r) <= CGRectGetMinY(s) &&
           CGRectGetMaxX(r) >= CGRectGetMaxX(s) && CGRectGetMaxY(r) >= CGRectGetMaxY(s);
}
static CGRect extents(double x0, double y0, double x1, double y1) {
    return CGRectMake(x0, y0, x1-x0, y1-y0);
}
CGRect CGRectIntersection(CGRect r, CGRect s) {
    double x0=hi(CGRectGetMinX(r),CGRectGetMinX(s)), y0=hi(CGRectGetMinY(r),CGRectGetMinY(s));
    double x1=lo(CGRectGetMaxX(r),CGRectGetMaxX(s)), y1=lo(CGRectGetMaxY(r),CGRectGetMaxY(s));
    return x1<x0 || y1<y0 ? CGRectNull : extents(x0,y0,x1,y1);
}
bool CGRectIntersectsRect(CGRect r, CGRect s) { return !CGRectIsEmpty(CGRectIntersection(r,s)); }
CGRect CGRectUnion(CGRect r, CGRect s) {
    if (CGRectIsNull(r)) return s;
    if (CGRectIsNull(s)) return r;
    return extents(lo(CGRectGetMinX(r),CGRectGetMinX(s)),lo(CGRectGetMinY(r),CGRectGetMinY(s)),
                   hi(CGRectGetMaxX(r),CGRectGetMaxX(s)),hi(CGRectGetMaxY(r),CGRectGetMaxY(s)));
}
CGAffineTransform CGAffineTransformMake(double a,double b,double c,double d,double x,double y) {
    return (CGAffineTransform){a,b,c,d,x,y};
}
CGAffineTransform CGAffineTransformMakeTranslation(double x,double y) { return CGAffineTransformMake(1,0,0,1,x,y); }
CGAffineTransform CGAffineTransformMakeScale(double x,double y) { return CGAffineTransformMake(x,0,0,y,0,0); }
CGPoint CGPointApplyAffineTransform(CGPoint p,CGAffineTransform t) {
    return CGPointMake(p.x*t.a+p.y*t.c+t.tx,p.x*t.b+p.y*t.d+t.ty);
}
CGSize CGSizeApplyAffineTransform(CGSize s,CGAffineTransform t) {
    return CGSizeMake(s.width*t.a+s.height*t.c,s.width*t.b+s.height*t.d);
}
CGRect CGRectApplyAffineTransform(CGRect r,CGAffineTransform t) {
    if (CGRectIsNull(r)) return r;
    CGPoint p = CGPointApplyAffineTransform(r.origin,t);
    CGSize v = r.size;
    return CGRectMake(p.x+lo(0,v.width*t.a)+lo(0,v.height*t.c),
                      p.y+lo(0,v.width*t.b)+lo(0,v.height*t.d),
                      __builtin_fabs(v.width*t.a)+__builtin_fabs(v.height*t.c),
                      __builtin_fabs(v.width*t.b)+__builtin_fabs(v.height*t.d));
}
CGAffineTransform CGAffineTransformConcat(CGAffineTransform u,CGAffineTransform t) {
    return CGAffineTransformMake(u.a*t.a+u.b*t.c, u.a*t.b+u.b*t.d, u.c*t.a+u.d*t.c, u.c*t.b+u.d*t.d,
                                 u.tx*t.a+u.ty*t.c+t.tx, u.tx*t.b+u.ty*t.d+t.ty);
}
CGAffineTransform CGAffineTransformTranslate(CGAffineTransform t,double x,double y) {
    return CGAffineTransformConcat(CGAffineTransformMakeTranslation(x,y),t);
}
CGAffineTransform CGAffineTransformScale(CGAffineTransform t,double x,double y) {
    return CGAffineTransformConcat(CGAffineTransformMakeScale(x,y),t);
}
CGAffineTransform CGAffineTransformInvert(CGAffineTransform t) {
    double k=t.a*t.d-t.b*t.c;
    if (!k) return t;
    return CGAffineTransformMake(t.d/k,-t.b/k,-t.c/k,t.a/k,(t.c*t.ty-t.d*t.tx)/k,(t.b*t.tx-t.a*t.ty)/k);
}
bool CGAffineTransformEqualToTransform(CGAffineTransform t,CGAffineTransform u) {
    return t.a==u.a && t.b==u.b && t.c==u.c && t.d==u.d && t.tx==u.tx && t.ty==u.ty;
}
bool CGAffineTransformIsIdentity(CGAffineTransform t) {
    return CGAffineTransformEqualToTransform(t,CGAffineTransformIdentity);
}
