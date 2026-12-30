#include <CoreGraphics/CoreGraphics.h>
#include "drawing.h"
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main(void) {
    CGRect a=CGRectMake(5,4,-4,-2), b=CGRectMake(2,3,5,6);
    CHECK(CGRectEqualToRect(CGRectIntersection(a,b),CGRectMake(2,3,3,1)));
    CHECK(CGRectEqualToRect(CGRectUnion(a,b),CGRectMake(1,2,6,7)));
    CHECK(!CGRectContainsPoint(a,CGPointMake(5,4)) && CGRectContainsPoint(a,CGPointMake(1,2)));
    CHECK(CGRectIsNull(CGRectIntersection(a,CGRectMake(8,8,8,8))));
    CHECK(CGRectEqualToRect(CGRectIntegral(CGRectMake(-0.5,-1.9,1.1,2)),CGRectMake(-1,-2,2,3)));
    CGAffineTransform t=CGAffineTransformScale(CGAffineTransformMakeTranslation(6,-4),-2,0.5);
    CHECK(CGAffineTransformIsIdentity(CGAffineTransformConcat(t,CGAffineTransformInvert(t))));
    CHECK(CGRectEqualToRect(CGRectApplyAffineTransform(a,t),CGRectMake(-4,-3,8,1)));
    CGColorSpaceRef rgb=CGColorSpaceCreateDeviceRGB();
    unsigned info=kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little;
    uint32_t data[48]={0};
    CHECK(!CGBitmapContextCreate(data,7,6,8,27,rgb,info));
    CHECK(!CGBitmapContextCreate(data,7,6,8,32,rgb,0));
    CGContextRef c=CGBitmapContextCreate(data,7,6,8,32,rgb,info);
    CHECK(c && CGBitmapContextGetWidth(c)==7 && CGBitmapContextGetBytesPerRow(c)==32);
    CGContextSetRGBFillColor(c,1,0,0,1);
    CGContextFillRect(c,CGRectMake(-12,-12,40,40));
    CGContextSaveGState(c);
    CGContextTranslateCTM(c,2,1);
    CGContextClipToRect(c,CGRectMake(0,0,2,3));
    CGContextSetRGBFillColor(c,0,0,1,0.5);
    CGContextFillRect(c,CGRectMake(-100,-100,200,200));
    for (int y=0;y<6;++y) for (int x=0;x<8;++x) {
        uint32_t want=x==7?0:(x>=2 && x<4 && y>=1 && y<4)?0xff7f0080:0xffff0000;
        CHECK(data[8*y+x]==want);
    }
    CGContextRestoreGState(c);
    CGContextClearRect(c,CGRectMake(0,0,7,6));
    CGContextFillEllipseInRect(c,CGRectMake(1,0,5,5));
    CHECK(data[2*8+3]==0xffff0000 && !data[0]);
    CGContextSetRGBFillColor(c,0,1,0,0.5);
    CGContextBeginPath(c);
    CGContextMoveToPoint(c,0,0); CGContextAddLineToPoint(c,7,0);
    CGContextAddLineToPoint(c,0,6); CGContextClosePath(c);
    CGContextFillPath(c);
    CHECK(data[0]==0x80008000 && !data[46]);
    CGContextSetAlpha(c,0.5);
    CGContextSetRGBFillColor(c,1,1,1,1);
    bx_draw_mask(c,CGRectMake(6,5,1,1),(const unsigned char[]){255},1,1);
    CHECK(data[46]==0x80808080);
    CGContextRelease(c);
    CGColorSpaceRelease(rgb);
    return 0;
}
