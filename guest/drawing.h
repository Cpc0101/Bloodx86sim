#ifndef BX_DRAWING_H
#define BX_DRAWING_H
#include <CoreGraphics/CoreGraphics.h>
struct CGColor { CGFloat r, g, b, a; };
CGImageRef bx_image_create(size_t, size_t, uint32_t *);
const uint32_t *bx_image_pixels(CGImageRef);
CGImageRef bx_png_decode(const uint8_t *, size_t);
uint8_t *bx_png_encode(CGImageRef, size_t *);
void bx_rounded_rect(CGContextRef, CGRect, CGFloat radius);
void bx_draw_mask(CGContextRef, CGRect, const uint8_t *alpha, int width, int height);
#endif
