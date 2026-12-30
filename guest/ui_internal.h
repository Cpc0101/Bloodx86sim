#ifndef BX_UI_INTERNAL_H
#define BX_UI_INTERNAL_H
#include <UIKit/UIKit.h>
#include "drawing.h"
#include "guest.h"
@interface UIFont (BXText)
- (double)bx_width:(NSString *)text draw:(CGContextRef)c x:(double)x center:(double)y;
@end
UIResponder *bx_first_responder(void);
@interface UIResponder (BXFocus)
- (BOOL)bx_resign:(BOOL)force;
- (void)bx_didResign;
@end
@interface UITextField (BXEditing)
- (NSString *)bx_value;
- (BOOL)bx_type:(NSString *)text;
@end
void bx_request_frame(void);
void bx_request_rect(CGRect);
void bx_set_window(UIWindow *);
@interface UISlider (BXInput)
- (CGFloat)bx_position;
- (void)bx_adjust:(CGFloat)position;
- (void)bx_trackFrom:(CGPoint)from to:(CGPoint)to;
@end
@interface UISwitch (BXInput)
- (void)bx_setOn:(BOOL)value;
@end
@interface UIScrollView (BXInput)
- (BOOL)bx_dragBy:(CGPoint)delta;
- (void)bx_indicators;
@end
@interface UIView (BXRendering)
- (void)bx_setController:(UIViewController *)owner;
- (void)bx_render:(CGContextRef)context alpha:(CGFloat)alpha depth:(unsigned)depth;
- (void)bx_elements:(NSMutableArray *)elements origin:(CGPoint)origin clip:(CGRect)clip depth:(unsigned)depth;
@end
typedef struct bx_display BXDisplay;
BXDisplay *bx_open_display(size_t width, size_t height);
CGContextRef bx_begin(BXDisplay *);
uint64_t bx_present(BXDisplay *);
void bx_close_display(BXDisplay *);
#endif
