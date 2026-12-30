// SDK-free arm64 Simulator declarations for the CPU drawing subset.
#ifndef BX_CORE_GRAPHICS_H
#define BX_CORE_GRAPHICS_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef double CGFloat;
typedef struct CGPoint { CGFloat x, y; } CGPoint;
typedef struct CGSize { CGFloat width, height; } CGSize;
typedef struct CGRect { CGPoint origin; CGSize size; } CGRect;
typedef struct CGAffineTransform { CGFloat a, b, c, d, tx, ty; } CGAffineTransform;
static inline CGPoint CGPointMake(CGFloat x, CGFloat y) { return (CGPoint){x,y}; }
static inline CGSize CGSizeMake(CGFloat w, CGFloat h) { return (CGSize){w,h}; }
static inline CGRect CGRectMake(CGFloat x, CGFloat y, CGFloat w, CGFloat h) { return (CGRect){{x,y},{w,h}}; }
extern const CGPoint CGPointZero;
extern const CGSize CGSizeZero;
extern const CGRect CGRectZero, CGRectNull;
extern const CGAffineTransform CGAffineTransformIdentity;
CGFloat CGRectGetMinX(CGRect);
CGFloat CGRectGetMinY(CGRect);
CGFloat CGRectGetMaxX(CGRect);
CGFloat CGRectGetMaxY(CGRect);
CGFloat CGRectGetMidX(CGRect);
CGFloat CGRectGetMidY(CGRect);
CGFloat CGRectGetWidth(CGRect);
CGFloat CGRectGetHeight(CGRect);
CGRect CGRectStandardize(CGRect);
CGRect CGRectInset(CGRect, CGFloat, CGFloat);
CGRect CGRectOffset(CGRect, CGFloat, CGFloat);
CGRect CGRectIntegral(CGRect);
CGRect CGRectIntersection(CGRect, CGRect);
CGRect CGRectUnion(CGRect, CGRect);
bool CGRectIntersectsRect(CGRect, CGRect);
bool CGRectIsNull(CGRect);
bool CGRectIsEmpty(CGRect);
bool CGRectContainsRect(CGRect, CGRect);
bool CGRectContainsPoint(CGRect, CGPoint);
bool CGRectEqualToRect(CGRect, CGRect);
bool CGPointEqualToPoint(CGPoint, CGPoint);
bool CGSizeEqualToSize(CGSize, CGSize);
CGAffineTransform CGAffineTransformMake(CGFloat, CGFloat, CGFloat, CGFloat, CGFloat, CGFloat);
CGAffineTransform CGAffineTransformMakeTranslation(CGFloat, CGFloat);
CGAffineTransform CGAffineTransformMakeScale(CGFloat, CGFloat);
CGAffineTransform CGAffineTransformTranslate(CGAffineTransform, CGFloat, CGFloat);
CGAffineTransform CGAffineTransformScale(CGAffineTransform, CGFloat, CGFloat);
CGAffineTransform CGAffineTransformConcat(CGAffineTransform, CGAffineTransform);
CGAffineTransform CGAffineTransformInvert(CGAffineTransform);
bool CGAffineTransformIsIdentity(CGAffineTransform);
bool CGAffineTransformEqualToTransform(CGAffineTransform, CGAffineTransform);
CGPoint CGPointApplyAffineTransform(CGPoint, CGAffineTransform);
CGSize CGSizeApplyAffineTransform(CGSize, CGAffineTransform);
CGRect CGRectApplyAffineTransform(CGRect, CGAffineTransform);

typedef struct CGContext *CGContextRef;
typedef struct CGImage *CGImageRef;
typedef int CGInterpolationQuality;
enum { kCGInterpolationDefault=0, kCGInterpolationNone=1, kCGInterpolationLow=2,
       kCGInterpolationMedium=4, kCGInterpolationHigh=3 };
typedef struct CGColorSpace *CGColorSpaceRef;
typedef const struct CGColor *CGColorRef;
typedef unsigned CGBitmapInfo;
enum { kCGImageAlphaPremultipliedFirst=2, kCGBitmapByteOrder32Little=2<<12 };
CGColorSpaceRef CGColorSpaceCreateDeviceRGB(void);
void CGColorSpaceRelease(CGColorSpaceRef);
CGContextRef CGBitmapContextCreate(void *, size_t, size_t, size_t, size_t, CGColorSpaceRef, CGBitmapInfo);
CGImageRef CGBitmapContextCreateImage(CGContextRef);
CGImageRef CGImageRetain(CGImageRef);
void CGImageRelease(CGImageRef);
CGImageRef CGImageCreateCopy(CGImageRef);
CGImageRef CGImageCreateWithImageInRect(CGImageRef, CGRect);
size_t CGImageGetWidth(CGImageRef);
size_t CGImageGetHeight(CGImageRef);
size_t CGImageGetBytesPerRow(CGImageRef);
size_t CGImageGetBitsPerComponent(CGImageRef);
size_t CGImageGetBitsPerPixel(CGImageRef);
void CGContextDrawImage(CGContextRef, CGRect, CGImageRef);
void CGContextSetInterpolationQuality(CGContextRef, CGInterpolationQuality);
CGInterpolationQuality CGContextGetInterpolationQuality(CGContextRef);
void *CGBitmapContextGetData(CGContextRef);
size_t CGBitmapContextGetWidth(CGContextRef);
size_t CGBitmapContextGetHeight(CGContextRef);
size_t CGBitmapContextGetBytesPerRow(CGContextRef);
CGContextRef CGContextRetain(CGContextRef);
void CGContextRelease(CGContextRef);
void CGContextSaveGState(CGContextRef);
void CGContextRestoreGState(CGContextRef);
void CGContextTranslateCTM(CGContextRef, CGFloat, CGFloat);
void CGContextScaleCTM(CGContextRef, CGFloat, CGFloat);
CGAffineTransform CGContextGetCTM(CGContextRef);
void CGContextClipToRect(CGContextRef, CGRect);
CGRect CGContextGetClipBoundingBox(CGContextRef);
void CGContextSetRGBFillColor(CGContextRef, CGFloat, CGFloat, CGFloat, CGFloat);
void CGContextSetRGBStrokeColor(CGContextRef, CGFloat, CGFloat, CGFloat, CGFloat);
void CGContextSetFillColorWithColor(CGContextRef, CGColorRef);
void CGContextSetStrokeColorWithColor(CGContextRef, CGColorRef);
void CGContextSetAlpha(CGContextRef, CGFloat);
void CGContextSetLineWidth(CGContextRef, CGFloat);
void CGContextFillRect(CGContextRef, CGRect);
void CGContextClearRect(CGContextRef, CGRect);
void CGContextStrokeRect(CGContextRef, CGRect);
void CGContextFillEllipseInRect(CGContextRef, CGRect);
void CGContextStrokeEllipseInRect(CGContextRef, CGRect);
void CGContextBeginPath(CGContextRef);
void CGContextMoveToPoint(CGContextRef, CGFloat, CGFloat);
void CGContextAddLineToPoint(CGContextRef, CGFloat, CGFloat);
void CGContextAddCurveToPoint(CGContextRef, CGFloat, CGFloat, CGFloat, CGFloat, CGFloat, CGFloat);
void CGContextClosePath(CGContextRef);
void CGContextFillPath(CGContextRef);
void CGContextStrokePath(CGContextRef);
#endif
