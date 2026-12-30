#import <UIKit/UIKit.h>
@interface Coast : UIView
@property(nonatomic) BOOL resting;
@end
static inline UIColor *ink(unsigned rgb) {
    return [UIColor colorWithRed:(rgb>>16)/255.0 green:((rgb>>8)&255)/255.0 blue:(rgb&255)/255.0 alpha:1];
}
