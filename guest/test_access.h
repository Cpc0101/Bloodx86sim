#ifndef BX_TEST_ACCESS_H
#define BX_TEST_ACCESS_H
#include <Foundation/Foundation.h>
NSArray *bx_ui_elements(void);
BOOL bx_ui_control(long x,long y,NSString *identifier,BOOL press);
BOOL bx_ui_swipe(long x,long y,long x2,long y2);
BOOL bx_ui_adjust(long x,long y,NSString *identifier,double position);
BOOL bx_ui_type(NSString *text);
int bx_xctest_run(void);
#endif
