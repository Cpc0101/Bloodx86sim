#import <UIKit/UIKit.h>
#include "guest.h"

extern long write(int,const void *,size_t);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

static int graphics(void) {
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(1,1.5),NO,2);
    CGContextRef c=UIGraphicsGetCurrentContext();
    CHECK(c && CGBitmapContextGetWidth(c)==2 && CGBitmapContextGetHeight(c)==3);
    CGContextSetRGBFillColor(c,1,0,0,0.5);
    UIRectFill(CGRectMake(0,0,1,1.5));
    CGContextSetRGBFillColor(c,0,0,1,1);
    UIRectFill(CGRectMake(0.5,0,0.5,0.5));
    UIImage *image=UIGraphicsGetImageFromCurrentImageContext();
    CHECK(image && image.scale==2 && image.size.height==1.5);
    CGContextClearRect(c,CGRectMake(0,0,1,1.5));
    UIGraphicsBeginImageContext(CGSizeMake(4,4));
    CHECK(c!=UIGraphicsGetCurrentContext());
    [UIColor.whiteColor setFill];
    UIRectFill(CGRectMake(0,0,4,4));
    UIImageView *view=[[UIImageView alloc] initWithImage:image];
    CHECK(!view.userInteractionEnabled && view.frame.size.width==1);
    view.frame=CGRectMake(0,0,4,4);
    view.contentMode=UIViewContentModeCenter;
    CGContextRef canvas=UIGraphicsGetCurrentContext();
    uint32_t *pixels=CGBitmapContextGetData(canvas);
    CGContextSetInterpolationQuality(canvas,kCGInterpolationNone);
    CGContextSaveGState(canvas);
    CGContextSetInterpolationQuality(canvas,kCGInterpolationHigh);
    CGContextRestoreGState(canvas);
    CHECK(CGContextGetInterpolationQuality(canvas)==kCGInterpolationNone);
    UIImage *regular=[UIImage imageWithCGImage:image.CGImage];
    view.image=regular;
    [view drawRect:view.bounds];
    CHECK(pixels[0]==0xffffffff && pixels[1]==0xffff7f7f && pixels[2]==0xff0000ff);
    CGContextClearRect(canvas,CGRectMake(0,0,4,4));
    [regular drawAtPoint:CGPointZero];
    CHECK(pixels[0]==0x80800000 && pixels[1]==0xff0000ff && !pixels[2]);
    CGImageRef crop=CGImageCreateWithImageInRect(image.CGImage,CGRectMake(1,0,10,10));
    CHECK(CGImageGetWidth(crop)==1 && CGImageGetHeight(crop)==3 && CGImageGetBytesPerRow(crop)==4);
    CHECK(!CGImageCreateWithImageInRect(image.CGImage,CGRectMake(2,0,2,2)));
    CHECK(!CGImageCreateWithImageInRect(image.CGImage,CGRectMake(__builtin_nan(""),0,2,2)));
    CHECK(!CGImageCreateWithImageInRect(image.CGImage,CGRectMake(0,0,2,__builtin_inf())));
    CHECK(!CGImageCreateWithImageInRect(image.CGImage,CGRectMake(-1e300,-1e300,1,1)));
    UIImage *rotated=[UIImage imageWithCGImage:crop scale:1 orientation:UIImageOrientationRight];
    CGImageRelease(crop);
    CHECK(rotated.size.width==3 && rotated.size.height==1);
    [rotated drawAtPoint:CGPointMake(0,3)];
    CHECK(pixels[12]==0x80800000 && pixels[14]==0xff0000ff);
    CGContextClearRect(canvas,CGRectMake(0,0,4,4));
    CGContextSetInterpolationQuality(canvas,kCGInterpolationHigh);
    [regular drawInRect:CGRectMake(0,0,3,3)];
    CHECK(pixels[0]==0x80800000 && pixels[1]==0xc0400080 && pixels[2]==0xff0000ff);
    CGContextClearRect(canvas,CGRectMake(0,0,4,4));
    CGContextSetAlpha(canvas,0.5);
    [regular drawAtPoint:CGPointZero];
    CHECK(pixels[0]==0x40400000 && pixels[1]==0x80000080);
    UIGraphicsEndImageContext();
    CHECK(UIGraphicsGetCurrentContext()==c);
    UIGraphicsEndImageContext();
    CHECK(!UIGraphicsGetCurrentContext() && !UIGraphicsGetImageFromCurrentImageContext());
    CHECK(!UIImagePNGRepresentation(nil) && ![UIImage imageNamed:@"../outside"]);
    return 0;
}

int main(int argc,char **argv) {
    @autoreleasepool {
        int code=graphics();
        if (code) return code;
        for (int i=1;i<argc;i++) @autoreleasepool {
            NSString *name=[NSString stringWithUTF8String:argv[i]];
            UIImage *im=[UIImage imageNamed:name];
            if ([name hasPrefix:@"bad"]) { CHECK(!im); continue; }
            CHECK(im!=nil);
            size_t w=CGImageGetWidth(im.CGImage),h=CGImageGetHeight(im.CGImage);
            CHECK(im.scale==([name hasPrefix:@"retina"]?2:1));
            CHECK(im.size.width*im.scale==w && im.size.height*im.scale==h);
            NSData *png=UIImagePNGRepresentation(im);
            CHECK(png.length && [UIImage imageWithData:png].size.width==w);
            UIGraphicsBeginImageContext(CGSizeMake(w,h));
            [im drawInRect:CGRectMake(0,0,w,h)];
            void *pixels=CGBitmapContextGetData(UIGraphicsGetCurrentContext());
            uint32_t header[]={w,h,png.length};
            CHECK(write(1,header,sizeof header)==sizeof header);
            CHECK(write(1,pixels,4*w*h)==(long)(4*w*h));
            CHECK(write(1,png.bytes,png.length)==(long)png.length);
            UIGraphicsEndImageContext();
        }
        return 0;
    }
}
