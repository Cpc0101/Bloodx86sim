// CPU bitmap context used by the SDK-free UI. Storage is premultiplied BGRA8.
// Rasterization is local to the guest and never accesses a Linux display.
#include "drawing.h"
#include "guest.h"
extern void memset_pattern4(void *, const void *, size_t);
typedef struct { int x, y, right, bottom; } Box;
typedef struct {
    Box clip;
    CGAffineTransform transform;
    uint32_t fill, stroke;
    double opacity, line;
    CGInterpolationQuality interpolation;
} State;
enum { MAX_STATES = 160, MAX_POINTS = 512 };
struct CGContext {
    atomic_uint refs;
    uint32_t *pixels;
    size_t width, height, stride;
    bool owns;
    State now, saved[MAX_STATES];
    unsigned depth, count, start;
    CGPoint points[MAX_POINTS];
    bool move[MAX_POINTS];
};
static double min(double a, double b) { return a < b ? a : b; }
static double max(double a, double b) { return a > b ? a : b; }
static double clamp(double x, double a, double b) { return x > a ? min(x, b) : a; }
static double root(double v) {
    double out;
    __asm__("fsqrt %d0, %d1" : "=w"(out) : "w"(v));
    return out;
}
static unsigned byte(double x) { return (unsigned)(clamp(x, 0, 1)*255 + 0.5); }
static uint32_t color(double r, double g, double b, double a) {
    return byte(a)<<24 | byte(r)<<16 | byte(g)<<8 | byte(b);
}
static uint32_t paint(CGContextRef c, uint32_t v) {
    return ((uint32_t)((v>>24)*c->now.opacity+0.5)<<24) | (v & 0xffffff);
}
static Box bounds(CGContextRef c, double x, double y, double x1, double y1) {
    Box b = c->now.clip;
    return (Box){clamp(x, b.x, b.right), clamp(y, b.y, b.bottom),
                 clamp(__builtin_ceil(x1), b.x, b.right), clamp(__builtin_ceil(y1), b.y, b.bottom)};
}
static CGRect transform(CGContextRef c, CGRect r) { return CGRectApplyAffineTransform(r, c->now.transform); }
static Box rectBox(CGContextRef c, CGRect r) {
    return bounds(c, r.origin.x, r.origin.y, r.origin.x + r.size.width, r.origin.y + r.size.height);
}
static inline uint32_t mix(uint32_t src, uint32_t dst, unsigned a) {
    if (a == 255) return src | 0xff000000;
    if (!a) return dst;
    unsigned b = 255 - a;
    unsigned rb = (src & 0xff00ff)*a + (dst & 0xff00ff)*b + 0x800080;
    unsigned g = (src & 0xff00)*a + (dst & 0xff00)*b + 0x8000;
    return ((a + (((dst>>24)*b+127)/255))<<24) |
           (((rb + ((rb>>8)&0xff00ff))>>8)&0xff00ff) | (((g + (g>>8))>>8)&0xff00);
}
static void span(CGContextRef c, int y, int x0, int x1, uint32_t v) {
    if (x1 <= x0 || !(v>>24)) return;
    uint32_t *p = c->pixels + y*c->stride+x0;
    if ((v>>24) == 255) memset_pattern4(p,&v,4u*(x1-x0));
    else for (int x=x0; x<x1; ++x,++p) *p=mix(v,*p,v>>24);
}
// Integrate horizontal coverage across a scanline. Shared by rounded
// rectangles, ellipses and the nonzero winding path fill.
static void edge(CGContextRef c, int y, double x0, double x1, uint32_t v) {
    Box b = c->now.clip;
    x0=clamp(x0,b.x,b.right);
    x1=clamp(x1,b.x,b.right);
    if (x1<=x0) return;
    int left=(int)x0, right=(int)x1;
    uint32_t *p=c->pixels+y*c->stride;
    if (left==right) { p[left]=mix(v,p[left],(v>>24)*(x1-x0)+0.5); return; }
    if (left<x0) { p[left]=mix(v,p[left],(v>>24)*(left+1-x0)+0.5); left++; }
    span(c,y,left,right,v);
    if (right<x1) p[right]=mix(v,p[right],(v>>24)*(x1-right)+0.5);
}
CGColorSpaceRef CGColorSpaceCreateDeviceRGB(void) {
    static unsigned rgb;
    return (CGColorSpaceRef)&rgb;
}
void CGColorSpaceRelease(CGColorSpaceRef s) { (void)s; }
CGContextRef CGBitmapContextCreate(void *data,size_t w,size_t h,size_t bits,size_t stride,
                                   CGColorSpaceRef rgb,CGBitmapInfo info) {
    if (!w || !h || w>16384 || h>16384 || bits!=8 || rgb!=CGColorSpaceCreateDeviceRGB() ||
        info!=(kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little) || ((uintptr_t)data&3)) return NULL;
    if (!stride) stride=4*w;
    if (stride<4*w || (stride&3) || stride>128*1024*1024/h) return NULL;
    CGContextRef c=calloc(1,sizeof *c);
    if (!c) return NULL;
    c->owns=!data;
    c->pixels=data ? data : calloc(h,stride);
    if (!c->pixels) { free(c); return NULL; }
    c->refs=1; c->width=w; c->height=h; c->stride=stride/4;
    c->now=(State){{0,0,(int)w,(int)h},CGAffineTransformIdentity,0xff000000,0xff000000,1,1,kCGInterpolationDefault};
    return c;
}
void *CGBitmapContextGetData(CGContextRef c) { return c?c->pixels:NULL; }
size_t CGBitmapContextGetWidth(CGContextRef c) { return c?c->width:0; }
size_t CGBitmapContextGetHeight(CGContextRef c) { return c?c->height:0; }
size_t CGBitmapContextGetBytesPerRow(CGContextRef c) { return c?c->stride*4:0; }
CGContextRef CGContextRetain(CGContextRef c) { if (c) ++c->refs; return c; }
void CGContextRelease(CGContextRef c) {
    if (c && !--c->refs) { if (c->owns) free(c->pixels); free(c); }
}
void CGContextSaveGState(CGContextRef c) {
    if (c->depth<MAX_STATES) c->saved[c->depth]=c->now;
    ++c->depth;
}
void CGContextRestoreGState(CGContextRef c) {
    if (c->depth && --c->depth<MAX_STATES) c->now=c->saved[c->depth];
}
void CGContextTranslateCTM(CGContextRef c,double x,double y) { c->now.transform=CGAffineTransformTranslate(c->now.transform,x,y); }
void CGContextScaleCTM(CGContextRef c,double x,double y) { c->now.transform=CGAffineTransformScale(c->now.transform,x,y); }
CGAffineTransform CGContextGetCTM(CGContextRef c) { return c->now.transform; }
void CGContextClipToRect(CGContextRef c,CGRect r) {
    c->now.clip=CGRectIsEmpty(r)?(Box){0}:rectBox(c,transform(c,r));
}
CGRect CGContextGetClipBoundingBox(CGContextRef c) {
    Box b=c->now.clip;
    if (b.x>=b.right || b.y>=b.bottom) return CGRectNull;
    CGRect r=CGRectMake(b.x,b.y,b.right-b.x,b.bottom-b.y);
    return CGRectApplyAffineTransform(r,CGAffineTransformInvert(c->now.transform));
}
void CGContextSetAlpha(CGContextRef c,double a) { c->now.opacity=clamp(a,0,1); }
void CGContextSetLineWidth(CGContextRef c,double width) { c->now.line=clamp(width,0,65536); }
void CGContextSetRGBFillColor(CGContextRef c,double r,double g,double b,double a) { c->now.fill=color(r,g,b,a); }
void CGContextSetRGBStrokeColor(CGContextRef c,double r,double g,double b,double a) { c->now.stroke=color(r,g,b,a); }
void CGContextSetFillColorWithColor(CGContextRef c,CGColorRef v) { if (v) CGContextSetRGBFillColor(c,v->r,v->g,v->b,v->a); }
void CGContextSetStrokeColorWithColor(CGContextRef c,CGColorRef v) { if (v) CGContextSetRGBStrokeColor(c,v->r,v->g,v->b,v->a); }
void CGContextFillRect(CGContextRef c,CGRect rect) {
    if (CGRectIsEmpty(rect)) return;
    Box b=rectBox(c,transform(c,rect));
    if (b.x>=b.right || b.y>=b.bottom) return;
    uint32_t v=paint(c,c->now.fill);
    if ((v>>24)==255 && !b.x && b.right==(int)c->stride)
        memset_pattern4(c->pixels+b.y*c->stride,&v,(b.bottom-b.y)*c->stride*4);
    else for (int y=b.y; y<b.bottom; ++y) span(c,y,b.x,b.right,v);
}
void CGContextClearRect(CGContextRef c,CGRect rect) {
    if (CGRectIsEmpty(rect)) return;
    Box b=rectBox(c,transform(c,rect));
    if (b.right<=b.x) return;
    for (int y=b.y; y<b.bottom; ++y) memset(c->pixels+y*c->stride+b.x,0,4u*(b.right-b.x));
}
static double chord(double y,double ry,double rx) {
    double t=y/ry;
    return rx*root(max(0,1-t*t));
}
void bx_rounded_rect(CGContextRef c,CGRect rect,CGFloat radius) {
    CGRect r=transform(c,rect);
    double w=r.size.width, h=r.size.height;
    double k=min(__builtin_fabs(c->now.transform.a),__builtin_fabs(c->now.transform.d));
    double rad=min(k*radius,min(w,h)/2);
    if (!(rad>0)) { CGContextFillRect(c,rect); return; }
    Box b=rectBox(c,r);
    uint32_t v=paint(c,c->now.fill);
    for (int y=b.y; y<b.bottom; ++y) {
        double t=max(0,__builtin_fabs(y+0.5-r.origin.y-h/2)-(h/2-rad));
        double inset=t ? rad-chord(t,rad,rad) : 0;
        edge(c,y,r.origin.x+inset,r.origin.x+w-inset,v);
    }
}
static void ellipse(CGContextRef c,CGRect rect,bool stroke) {
    CGRect r=transform(c,rect);
    double cx=CGRectGetMidX(r), cy=CGRectGetMidY(r);
    double line=stroke ? c->now.line/2 : 0;
    double rx=r.size.width/2+line, ry=r.size.height/2+line;
    if (!(rx>0 && ry>0)) return;
    Box b=bounds(c,cx-rx,cy-ry,cx+rx,cy+ry);
    uint32_t v=paint(c,stroke?c->now.stroke:c->now.fill);
    for (int y=b.y; y<b.bottom; ++y) {
        double t=y+0.5-cy, dx=chord(t,ry,rx);
        if (stroke && __builtin_fabs(t)<ry-2*line && rx>2*line) {
            double d=chord(t,ry-2*line,rx-2*line);
            edge(c,y,cx-dx,cx-d,v);
            edge(c,y,cx+d,cx+dx,v);
        } else edge(c,y,cx-dx,cx+dx,v);
    }
}
void CGContextFillEllipseInRect(CGContextRef c,CGRect r) { ellipse(c,r,false); }
void CGContextStrokeEllipseInRect(CGContextRef c,CGRect r) { ellipse(c,r,true); }
static void segment(CGContextRef c,CGPoint p,CGPoint q) {
    double r=c->now.line*__builtin_fabs(c->now.transform.a)/2+0.5;
    Box b=bounds(c,min(p.x,q.x)-r,min(p.y,q.y)-r,max(p.x,q.x)+r,max(p.y,q.y)+r);
    double dx=q.x-p.x,dy=q.y-p.y,n=dx*dx+dy*dy;
    uint32_t v=paint(c,c->now.stroke);
    for (int y=b.y; y<b.bottom; ++y) {
        uint32_t *row=c->pixels+y*c->stride;
        for (int x=b.x; x<b.right; ++x) {
            double u=x+0.5-p.x, w=y+0.5-p.y;
            double t=n ? clamp((u*dx+w*dy)/n,0,1) : 0;
            u-=dx*t; w-=dy*t;
            double a=clamp(r-root(u*u+w*w),0,1);
            row[x]=mix(v,row[x],a*(v>>24)+0.5);
        }
    }
}
void CGContextStrokeRect(CGContextRef c,CGRect r) {
    r=transform(c,r);
    CGPoint p=r.origin, q=CGPointMake(CGRectGetMaxX(r),p.y);
    CGPoint s=CGPointMake(q.x,CGRectGetMaxY(r)), t=CGPointMake(p.x,s.y);
    segment(c,p,q); segment(c,q,s); segment(c,s,t); segment(c,t,p);
}
void CGContextBeginPath(CGContextRef c) { c->count=0; }
static void point(CGContextRef c,CGPoint p,bool move) {
    if (c->count==MAX_POINTS) return;
    if (!c->count || move) c->start=c->count;
    c->move[c->count]=!c->count||move;
    c->points[c->count++]=p;
}
static CGPoint convert(CGContextRef c,double x,double y) {
    return CGPointApplyAffineTransform(CGPointMake(x,y),c->now.transform);
}
void CGContextMoveToPoint(CGContextRef c,double x,double y) { point(c,convert(c,x,y),true); }
void CGContextAddLineToPoint(CGContextRef c,double x,double y) { point(c,convert(c,x,y),false); }
void CGContextClosePath(CGContextRef c) { if (c->count) point(c,c->points[c->start],false); }
void CGContextAddCurveToPoint(CGContextRef c,double x,double y,double a,double b,double u,double v) {
    if (!c->count) return;
    CGPoint p=c->points[c->count-1], q=convert(c,x,y), r=convert(c,a,b), s=convert(c,u,v);
    for (int i=1; i<=24; ++i) {
        double t=i/24.0, m=1-t, k=m*m*m, l=3*m*m*t, f=3*m*t*t, g=t*t*t;
        point(c,CGPointMake(k*p.x+l*q.x+f*r.x+g*s.x,k*p.y+l*q.y+f*r.y+g*s.y),false);
    }
}
void CGContextStrokePath(CGContextRef c) {
    for (unsigned i=1; i<c->count; ++i)
        if (!c->move[i]) segment(c,c->points[i-1],c->points[i]);
    c->count=0;
}
void CGContextFillPath(CGContextRef c) {
    struct Crossing { double x; int step; } cross[MAX_POINTS];
    double top=c->height, bottom=0;
    for (unsigned i=0; i<c->count; ++i) {
        top=min(top,c->points[i].y);
        bottom=max(bottom,c->points[i].y);
    }
    Box b=bounds(c,0,top,c->width,bottom);
    uint32_t v=paint(c,c->now.fill);
    for (int y=b.y; y<b.bottom; ++y) {
        unsigned n=0, first=0;
        for (unsigned i=0; i<c->count; ++i) {
            if (c->move[i]) first=i;
            CGPoint p=c->points[i], q=c->points[i+1==c->count || c->move[i+1]?first:i+1];
            double t=y+0.5;
            if ((p.y>t)==(q.y>t)) continue;
            double x=p.x+(q.x-p.x)*(t-p.y)/(q.y-p.y);
            unsigned j=n++;
            while (j && cross[j-1].x>x) { cross[j]=cross[j-1]; --j; }
            cross[j]=(struct Crossing){x,p.y>t?1:-1};
        }
        double left=0;
        int winding=0;
        for (unsigned i=0; i<n; ++i) {
            if (!winding) left=cross[i].x;
            winding+=cross[i].step;
            if (!winding) edge(c,y,left,cross[i].x,v);
        }
    }
    c->count=0;
}
// The source has one byte per sample, baseline-relative origin supplied by UIFont.
void bx_draw_mask(CGContextRef c,CGRect dest,const uint8_t *mask,int w,int h) {
    CGRect r=transform(c,dest);
    if (!mask || w<=0 || h<=0 || !(r.size.width>0 && r.size.height>0)) return;
    Box b=rectBox(c,r);
    uint32_t v=paint(c,c->now.fill);
    for (int y=b.y; y<b.bottom; ++y) {
        double fy=clamp((y+0.5-r.origin.y)*h/r.size.height-0.5,0,h-1);
        int sy=fy, y1=sy+1<h?sy+1:sy;
        uint32_t *row=c->pixels+y*c->stride;
        const uint8_t *p=mask+(size_t)sy*w, *q=mask+(size_t)y1*w;
        for (int x=b.x; x<b.right; ++x) {
            double fx=clamp((x+0.5-r.origin.x)*w/r.size.width-0.5,0,w-1);
            int sx=fx, x1=sx+1<w?sx+1:sx;
            double a=p[sx]+(p[x1]-p[sx])*(fx-sx);
            double d=q[sx]+(q[x1]-q[sx])*(fx-sx);
            double alpha=a+(d-a)*(fy-sy);
            row[x]=mix(v,row[x],(unsigned)(alpha*(v>>24)+127.5)/255);
        }
    }
}

// An image owns an immutable, tightly packed premultiplied BGRA snapshot.
// A context may have a borrowed pixel pointer and padding at each row end.
struct CGImage {
    atomic_uint refs;
    size_t w, h;
    uint32_t *pixels;
};
CGImageRef bx_image_create(size_t w,size_t h,uint32_t *pixels) {
    if (!w || !h || w>16384 || h>16384 || w*h>(32u<<20)) return NULL;
    CGImageRef im=malloc(sizeof *im);
    if (!im) return NULL;
    im->pixels=pixels?pixels:malloc(w*h*4);
    if (!im->pixels) { free(im); return NULL; }
    im->refs=1;
    im->w=w;
    im->h=h;
    return im;
}
const uint32_t *bx_image_pixels(CGImageRef im) { return im?im->pixels:NULL; }
size_t CGImageGetWidth(CGImageRef im) { return im?im->w:0; }
size_t CGImageGetHeight(CGImageRef im) { return im?im->h:0; }
size_t CGImageGetBytesPerRow(CGImageRef im) { return im?im->w*4:0; }
size_t CGImageGetBitsPerComponent(CGImageRef im) { return im?8:0; }
size_t CGImageGetBitsPerPixel(CGImageRef im) { return im?32:0; }
CGImageRef CGImageRetain(CGImageRef im) { if (im) ++im->refs; return im; }
void CGImageRelease(CGImageRef im) {
    if (im && !--im->refs) { free(im->pixels); free(im); }
}
CGImageRef CGImageCreateCopy(CGImageRef im) { return CGImageRetain(im); }
static CGImageRef snapshot(const uint32_t *src,size_t stride,size_t w,size_t h) {
    CGImageRef im=bx_image_create(w,h,NULL);
    if (im) {
        if (stride==w) memcpy(im->pixels,src,w*h*4);
        else for (size_t y=0;y<h;y++) memcpy(im->pixels+y*w,src+y*stride,w*4);
    }
    return im;
}
CGImageRef CGBitmapContextCreateImage(CGContextRef c) {
    return c?snapshot(c->pixels,c->stride,c->width,c->height):NULL;
}
CGImageRef CGImageCreateWithImageInRect(CGImageRef im,CGRect r) {
    if (!im || CGRectIsEmpty(r)) return NULL;
    r=CGRectIntersection(CGRectMake(0,0,im->w,im->h),CGRectIntegral(r));
    if (CGRectIsEmpty(r) || r.origin.x < 0 || r.origin.y < 0 ||
        r.size.width <= 0 || r.size.height <= 0 ||
        r.size.width > im->w - r.origin.x || r.size.height > im->h - r.origin.y) return NULL;
    return snapshot(im->pixels+(size_t)r.origin.y*im->w+(size_t)r.origin.x,im->w,r.size.width,r.size.height);
}
void CGContextSetInterpolationQuality(CGContextRef c,CGInterpolationQuality q) {
    if (c) c->now.interpolation=q;
}
CGInterpolationQuality CGContextGetInterpolationQuality(CGContextRef c) {
    return c?c->now.interpolation:kCGInterpolationDefault;
}
static inline uint32_t lerp(uint32_t a,uint32_t b,unsigned t) {
    unsigned s=256-t;
    unsigned rb=(a&0xff00ff)*s+(b&0xff00ff)*t+0x800080;
    unsigned ga=((a>>8)&0xff00ff)*s+((b>>8)&0xff00ff)*t+0x800080;
    return ((rb>>8)&0xff00ff)|(ga&0xff00ff00);
}
static inline uint32_t over(uint32_t src,uint32_t dst,unsigned alpha) {
    if (!alpha || !(src>>24)) return dst;
    if (alpha==255 && (src>>24)==255) return src;
    unsigned inv=255-((src>>24)*alpha+127)/255;
    // All source components are already multiplied by the source alpha.
    uint32_t out=0;
    for (unsigned i=0;i<32;i+=8) {
        unsigned v=(((src>>i)&255)*alpha+((dst>>i)&255)*inv+127)/255;
        out|=(v>255?255:v)<<i;
    }
    return out;
}
void CGContextDrawImage(CGContextRef c,CGRect dest,CGImageRef im) {
    if (!c || !im || CGRectIsEmpty(dest)) return;
    CGRect r=transform(c,dest);
    if (CGRectIsEmpty(r)) return;
    Box b=rectBox(c,r);
    double dx=im->w/r.size.width,dy=im->h/r.size.height;
    bool nearest=c->now.interpolation==kCGInterpolationNone || (dx==1 && dy==1);
    unsigned alpha=byte(c->now.opacity);
    for (int y=b.y;y<b.bottom;y++) {
        double sy=(y+0.5-r.origin.y)*dy;
        if (c->now.transform.d<0) sy=im->h-sy;
        sy=clamp(sy-(nearest?0:0.5),0,im->h-1);
        size_t j=sy, next=j+1<im->h?j+1:j;
        const uint32_t *a=im->pixels+im->w*j, *z=im->pixels+im->w*next;
        unsigned ty=(sy-j)*256+0.5;
        uint32_t *dst=c->pixels+c->stride*y;
        for (int x=b.x;x<b.right;x++) {
            double sx=(x+0.5-r.origin.x)*dx;
            if (c->now.transform.a<0) sx=im->w-sx;
            sx=clamp(sx-(nearest?0:0.5),0,im->w-1);
            size_t i=sx;
            uint32_t v=a[i];
            if (!nearest) {
                size_t k=i+1<im->w?i+1:i;
                unsigned tx=(sx-i)*256+0.5;
                v=lerp(lerp(v,a[k],tx),lerp(z[i],z[k],tx),ty);
            }
            dst[x]=over(v,dst[x],alpha);
        }
    }
}
