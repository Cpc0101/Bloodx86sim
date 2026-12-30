#include "ui_internal.h"

struct glyph { unsigned offset; unsigned short advance; signed char x, y; unsigned char w, h; };
struct face { int size, ascent, descent; struct glyph glyphs[95]; };
#include "glyphs.h"

static _Thread_local CGContextRef contexts[32];
static _Thread_local unsigned depth;
CGContextRef UIGraphicsGetCurrentContext(void) { return depth && depth<=32 ? contexts[depth-1] : NULL; }
void UIGraphicsPushContext(CGContextRef c) { if (depth<32) contexts[depth]=c; ++depth; }
void UIGraphicsPopContext(void) { if (depth) --depth; }
void UIRectFill(CGRect r) {
    CGContextRef ctx=UIGraphicsGetCurrentContext();
    if (ctx) CGContextFillRect(ctx,r);
}
@implementation UIColor { struct CGColor _color; }
+ (UIColor *)colorWithRed:(double)r green:(double)g blue:(double)b alpha:(double)a {
    UIColor *v=[self new];
    v->_color=(struct CGColor){r,g,b,a};
    return v;
}
+ (UIColor *)colorWithWhite:(double)w alpha:(double)a { return [self colorWithRed:w green:w blue:w alpha:a]; }
+ (UIColor *)blackColor { return [self colorWithWhite:0 alpha:1]; }
+ (UIColor *)whiteColor { return [self colorWithWhite:1 alpha:1]; }
+ (UIColor *)clearColor { return [self colorWithWhite:0 alpha:0]; }
+ (UIColor *)blueColor { return [self colorWithRed:0 green:0 blue:1 alpha:1]; }
+ (UIColor *)redColor { return [self colorWithRed:1 green:0 blue:0 alpha:1]; }
+ (UIColor *)systemBlueColor { return [self colorWithRed:0 green:0.478 blue:1 alpha:1]; }
+ (UIColor *)labelColor { return self.blackColor; }
+ (UIColor *)systemBackgroundColor { return self.whiteColor; }
- (UIColor *)colorWithAlphaComponent:(double)a {
    return [UIColor colorWithRed:_color.r green:_color.g blue:_color.b alpha:a];
}
- (BOOL)getRed:(double *)r green:(double *)g blue:(double *)b alpha:(double *)a {
    if (r) *r=_color.r;
    if (g) *g=_color.g;
    if (b) *b=_color.b;
    if (a) *a=_color.a;
    return YES;
}
- (CGColorRef)CGColor { return &_color; }
- (void)setFill {
    CGContextRef c=UIGraphicsGetCurrentContext();
    if (c) CGContextSetFillColorWithColor(c,self.CGColor);
}
- (void)setStroke {
    CGContextRef c=UIGraphicsGetCurrentContext();
    if (c) CGContextSetStrokeColorWithColor(c,self.CGColor);
}
- (void)set { [self setFill]; [self setStroke]; }
@end

struct bx_metrics { int32_t x,y,width,height,advance; };
extern int __bx_text_mask(const void *,size_t,unsigned,unsigned,struct bx_metrics *,void *,size_t);

const UIFontWeight UIFontWeightRegular=0, UIFontWeightMedium=0.23, UIFontWeightSemibold=0.3, UIFontWeightBold=0.4;
@implementation UIFont {
    const struct face *_face;
    BOOL _bold;
}
+ (UIFont *)systemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight {
    UIFont *font=[self new];
    if (!(size>0 && size<=512)) size=17;
    font->_pointSize=size;
    font->_bold=weight>=UIFontWeightMedium;
    const struct face *variants=faces[font->_bold];
    font->_face=variants;
    for (size_t i=1;i<sizeof faces[0]/sizeof faces[0][0];++i)
        if (__builtin_fabs(variants[i].size-size)<__builtin_fabs(font->_face->size-size))
            font->_face=&variants[i];
    return font;
}
+ (UIFont *)systemFontOfSize:(CGFloat)size { return [self systemFontOfSize:size weight:UIFontWeightRegular]; }
+ (UIFont *)boldSystemFontOfSize:(CGFloat)size { return [self systemFontOfSize:size weight:UIFontWeightBold]; }
+ (UIFont *)monospacedDigitSystemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight {
    // The supplied fonts use tabular figures by default.
    return [self systemFontOfSize:size weight:weight];
}
- (double)lineHeight { return (_face->ascent+_face->descent)*_pointSize/_face->size; }
- (double)bx_width:(NSString *)text draw:(CGContextRef)c x:(double)x center:(double)y {
    const unsigned char *s=(const unsigned char *)text.UTF8String;
    double scale=_pointSize/_face->size;
    double baseline=__builtin_round(y+(_face->ascent-_face->descent)*scale/2);
    // Retain the fixed, allocation-free ASCII masks. Shape non-ASCII
    // lines as one run, so accents and bidirectional text keep context.
    size_t n=0;
    BOOL unicode=NO;
    for (;s && s[n] && s[n]!='\n' && n<=4096;++n) unicode|=s[n]>=128;
    if (unicode && n<=4096) {
        struct bx_metrics m;
        unsigned size=(unsigned)(__builtin_round(_pointSize*64));
        if (__bx_text_mask(s,n,size,_bold,&m,NULL,0)) {
            if (!c || !m.width || !m.height) return m.advance;
            size_t bytes=(size_t)m.width*m.height;
            uint8_t *mask=malloc(bytes);
            if (mask && __bx_text_mask(s,n,size,_bold,&m,mask,bytes)) {
                CGRect r=CGRectMake(__builtin_round(x)+m.x,baseline+m.y,m.width,m.height);
                bx_draw_mask(c,r,mask,m.width,m.height);
                free(mask);
                return m.advance;
            }
            free(mask);
        }
    }
    double width=0;
    while (s && *s && *s!='\n') {
        unsigned code=*s++;
        if (code>=128) while ((*s&0xc0)==0x80) ++s;
        if (code<32 || code>126) code='?';
        const struct glyph *g=_face->glyphs+code-32;
        if (c && g->w && g->h) {
            double left=x+width+g->x*scale;
            if (scale==1) left=__builtin_round(left);
            CGRect r=CGRectMake(left,baseline+g->y*scale,g->w*scale,g->h*scale);
            bx_draw_mask(c,r,coverage+g->offset,g->w,g->h);
        }
        width+=g->advance*scale/64;
    }
    return width;
}
@end

@implementation UILabel
- (instancetype)initWithFrame:(CGRect)r {
    if ((self=[super initWithFrame:r])) {
        self.userInteractionEnabled=NO;
        _font=[UIFont systemFontOfSize:17];
        _textColor=UIColor.labelColor;
    }
    return self;
}
- (void)setText:(NSString *)text {
    if (text==_text || [_text isEqualToString:text]) return;
    _text=[text copy];
    [self setNeedsDisplay];
}
- (void)setFont:(UIFont *)font { _font=font ?: [UIFont systemFontOfSize:17]; [self setNeedsDisplay]; }
- (void)setTextColor:(UIColor *)color { _textColor=color ?: UIColor.labelColor; [self setNeedsDisplay]; }
- (void)setTextAlignment:(NSTextAlignment)a { _textAlignment=a; [self setNeedsDisplay]; }
- (CGSize)sizeThatFits:(CGSize)size {
    (void)size;
    return CGSizeMake(__builtin_ceil([_font bx_width:_text draw:NULL x:0 center:0]),_font.lineHeight);
}
- (void)drawTextInRect:(CGRect)r {
    CGContextRef c=UIGraphicsGetCurrentContext();
    if (!c || !_text) return;
    double x=r.origin.x;
    if (_textAlignment==NSTextAlignmentCenter || _textAlignment==NSTextAlignmentRight) {
        double space=r.size.width-[_font bx_width:_text draw:NULL x:0 center:0];
        x+=_textAlignment==NSTextAlignmentCenter?space/2:space;
    }
    CGContextSaveGState(c);
    CGContextClipToRect(c,r);
    [_textColor setFill];
    [_font bx_width:_text draw:c x:x center:CGRectGetMidY(r)];
    CGContextRestoreGState(c);
}
- (void)drawRect:(CGRect)rect { (void)rect; [self drawTextInRect:self.bounds]; }
@end
