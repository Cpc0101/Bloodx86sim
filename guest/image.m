#include "ui_internal.h"

// Raw pixels are retained as declared, including orientation metadata.
// Rotate into a temporary snapshot only when actually needed for drawing.
static CGImageRef oriented(UIImage *image) {
    UIImageOrientation o=image.imageOrientation;
    CGImageRef src=image.CGImage;
    if (!src || o==UIImageOrientationUp) return CGImageRetain(src);
    size_t w=CGImageGetWidth(src), h=CGImageGetHeight(src);
    BOOL swap=(o&2)!=0;
    uint32_t *pixels=malloc(4*w*h);
    if (!pixels) return NULL;
    const uint32_t *input=bx_image_pixels(src);
    for (size_t y=0;y<h;y++) for (size_t x=0;x<w;x++) {
        size_t i,j;
        switch (o) {
        case UIImageOrientationDown: i=w-1-x; j=h-1-y; break;
        case UIImageOrientationLeft: i=y; j=w-1-x; break;
        case UIImageOrientationRight: i=h-1-y; j=x; break;
        case UIImageOrientationUpMirrored: i=w-1-x; j=y; break;
        case UIImageOrientationDownMirrored: i=x; j=h-1-y; break;
        case UIImageOrientationLeftMirrored: i=y; j=x; break;
        default: i=h-1-y; j=w-1-x; break;
        }
        pixels[j*(swap?h:w)+i]=*input++;
    }
    CGImageRef result=bx_image_create(swap?h:w,swap?w:h,pixels);
    if (!result) free(pixels);
    return result;
}
@implementation UIImage
+ (instancetype)imageNamed:(NSString *)name {
    if (!name.length) return nil;
    NSBundle *bundle=NSBundle.mainBundle;
    NSString *file=[bundle pathForResource:name ofType:nil];
    NSString *stem=[name hasSuffix:@".png"]?[name substringToIndex:name.length-4]:name;
    if (!file) file=[bundle pathForResource:stem ofType:@"png"];
    if (!file) file=[bundle pathForResource:[stem stringByAppendingString:@"@2x"] ofType:@"png"];
    if (!file) file=[bundle pathForResource:[stem stringByAppendingString:@"@3x"] ofType:@"png"];
    return file?[self imageWithContentsOfFile:file]:nil;
}
+ (instancetype)imageWithContentsOfFile:(NSString *)path { return [[self alloc] initWithContentsOfFile:path]; }
+ (instancetype)imageWithData:(NSData *)data { return [[self alloc] initWithData:data]; }
+ (instancetype)imageWithData:(NSData *)data scale:(CGFloat)scale { return [[self alloc] initWithData:data scale:scale]; }
+ (instancetype)imageWithCGImage:(CGImageRef)im { return [[self alloc] initWithCGImage:im]; }
+ (instancetype)imageWithCGImage:(CGImageRef)im scale:(CGFloat)scale orientation:(UIImageOrientation)o {
    return [[self alloc] initWithCGImage:im scale:scale orientation:o];
}
- (instancetype)initWithContentsOfFile:(NSString *)path {
    CGFloat scale=[path hasSuffix:@"@2x.png"]?2:[path hasSuffix:@"@3x.png"]?3:1;
    return [self initWithData:[NSData dataWithContentsOfFile:path] scale:scale];
}
- (instancetype)initWithData:(NSData *)data { return [self initWithData:data scale:1]; }
- (instancetype)initWithData:(NSData *)data scale:(CGFloat)scale {
    CGImageRef im=bx_png_decode(data.bytes,data.length);
    self=[self initWithCGImage:im scale:scale orientation:UIImageOrientationUp];
    CGImageRelease(im);
    return self;
}
- (instancetype)initWithCGImage:(CGImageRef)im {
    return [self initWithCGImage:im scale:1 orientation:UIImageOrientationUp];
}
- (instancetype)initWithCGImage:(CGImageRef)im scale:(CGFloat)scale orientation:(UIImageOrientation)o {
    if (!im || !(scale>0 && scale<=1024) || o<0 || o>7) return nil;
    if ((self=[super init])) {
        _CGImage=CGImageRetain(im);
        _scale=scale;
        _imageOrientation=o;
        CGFloat w=CGImageGetWidth(im)/scale, h=CGImageGetHeight(im)/scale;
        _size=o&2 ? CGSizeMake(h,w) : CGSizeMake(w,h);
    }
    return self;
}
- (void)dealloc { CGImageRelease(_CGImage); }
- (void)drawInRect:(CGRect)r {
    CGImageRef im=oriented(self);
    CGContextDrawImage(UIGraphicsGetCurrentContext(),r,im);
    CGImageRelease(im);
}
- (void)drawAtPoint:(CGPoint)p { [self drawInRect:(CGRect){p,_size}]; }
@end

NSData *UIImagePNGRepresentation(UIImage *image) {
    CGImageRef im=oriented(image);
    size_t n=0;
    uint8_t *data=bx_png_encode(im,&n);
    CGImageRelease(im);
    if (!data) return nil;
    NSData *result=[NSData dataWithBytes:data length:n];
    free(data);
    return result;
}

static _Thread_local struct { CGContextRef c; CGFloat scale; } canvas[32];
static _Thread_local unsigned level;
void UIGraphicsBeginImageContextWithOptions(CGSize size,BOOL opaque,CGFloat scale) {
    if (scale==0) scale=UIScreen.mainScreen.scale;
    double w=__builtin_ceil(size.width*scale), h=__builtin_ceil(size.height*scale);
    CGContextRef c=NULL;
    if (level<32 && scale>0 && scale<=1024 && w>0 && h>0 && w<=16384 && h<=16384 && w*h<=(8<<20)) {
        c=CGBitmapContextCreate(NULL,w,h,8,0,CGColorSpaceCreateDeviceRGB(),
                                kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little);
        if (c) {
            if (opaque) CGContextFillRect(c,CGRectMake(0,0,w,h));
            CGContextScaleCTM(c,scale,scale);
        }
    }
    if (level<32) { canvas[level].c=c; canvas[level].scale=scale; }
    ++level;
    UIGraphicsPushContext(c);
}
void UIGraphicsBeginImageContext(CGSize size) { UIGraphicsBeginImageContextWithOptions(size,NO,1); }
UIImage *UIGraphicsGetImageFromCurrentImageContext(void) {
    if (!level || level>32 || canvas[level-1].c!=UIGraphicsGetCurrentContext()) return nil;
    CGImageRef im=CGBitmapContextCreateImage(canvas[level-1].c);
    UIImage *result=[UIImage imageWithCGImage:im scale:canvas[level-1].scale orientation:UIImageOrientationUp];
    CGImageRelease(im);
    return result;
}
void UIGraphicsEndImageContext(void) {
    if (!level) return;
    UIGraphicsPopContext();
    if (--level<32) { CGContextRelease(canvas[level].c); canvas[level].c=NULL; }
}

@implementation UIImageView
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self=[super initWithFrame:frame])) self.userInteractionEnabled=NO;
    return self;
}
- (instancetype)initWithImage:(UIImage *)image { return [self initWithImage:image highlightedImage:nil]; }
- (instancetype)initWithImage:(UIImage *)image highlightedImage:(UIImage *)highlighted {
    if ((self=[self initWithFrame:(CGRect){CGPointZero,(image ?: highlighted).size}])) {
        _image=image; _highlightedImage=highlighted;
    }
    return self;
}
- (void)setImage:(UIImage *)image { _image=image; [self setNeedsDisplay]; }
- (void)setHighlightedImage:(UIImage *)image { _highlightedImage=image; [self setNeedsDisplay]; }
- (void)setHighlighted:(BOOL)value { _highlighted=value; [self setNeedsDisplay]; }
- (CGSize)sizeThatFits:(CGSize)size { (void)size; return (_image ?: _highlightedImage).size; }
- (void)drawRect:(CGRect)dirty {
    (void)dirty;
    UIImage *im=_highlighted && _highlightedImage?_highlightedImage:_image;
    if (!im || CGRectIsEmpty(self.bounds)) return;
    UIViewContentMode mode=self.contentMode;
    CGRect r=self.bounds;
    CGFloat w=im.size.width,h=im.size.height;
    if (mode==UIViewContentModeScaleAspectFit || mode==UIViewContentModeScaleAspectFill) {
        double sx=r.size.width/w,sy=r.size.height/h;
        double s=mode==UIViewContentModeScaleAspectFill?(sx>sy?sx:sy):(sx<sy?sx:sy);
        w*=s; h*=s;
    } else if (mode==UIViewContentModeScaleToFill || mode==UIViewContentModeRedraw) {
        [im drawInRect:r];
        return;
    }
    double x=CGRectGetMidX(r)-w/2, y=CGRectGetMidY(r)-h/2;
    if (mode==UIViewContentModeLeft || mode==UIViewContentModeTopLeft || mode==UIViewContentModeBottomLeft)
        x=r.origin.x;
    if (mode==UIViewContentModeRight || mode==UIViewContentModeTopRight || mode==UIViewContentModeBottomRight)
        x=CGRectGetMaxX(r)-w;
    if (mode==UIViewContentModeTop || mode==UIViewContentModeTopLeft || mode==UIViewContentModeTopRight)
        y=r.origin.y;
    if (mode==UIViewContentModeBottom || mode==UIViewContentModeBottomLeft || mode==UIViewContentModeBottomRight)
        y=CGRectGetMaxY(r)-h;
    [im drawInRect:CGRectMake(x,y,w,h)];
}
@end
