#include <XCTest/XCTest.h>
#include <UIKit/UIKit.h>
#include "test_access.h"

NSString *const XCUIKeyboardKeyDelete=@"\b";
NSString *const XCUIKeyboardKeyReturn=@"\n";
extern uint64_t bx_test_deadline(double);
extern BOOL bx_test_pump(uint64_t);
@interface XCUIElement ()
@property(nonatomic,copy) NSString *role, *key;
@property(nonatomic) NSUInteger index;
@end
@interface XCUIElementQuery ()
@property(nonatomic,copy) NSString *role;
@end

static BOOL matches(NSDictionary *e,NSString *role,NSString *key) {
    return [e[@"role"] isEqualToString:role] && (!key || [e[@"id"] isEqualToString:key] ||
        [e[@"label"] isEqualToString:key]);
}
@implementation XCUIElement
- (NSDictionary *)bx_lookup {
    NSUInteger i=0;
    for (NSDictionary *e in bx_ui_elements())
        if (matches(e,_role,_key) && i++==_index) return e;
    return nil;
}
- (BOOL)exists { return [self bx_lookup]!=nil; }
- (BOOL)isEnabled { return [[self bx_lookup][@"enabled"] boolValue]; }
- (BOOL)isSelected { return [[self bx_lookup][@"selected"] boolValue]; }
- (NSString *)identifier { return [self bx_lookup][@"id"]; }
- (NSString *)label { return [self bx_lookup][@"label"]; }
- (id)value {
    NSDictionary *info=[self bx_lookup];
    return info[@"value"] ?: info[@"text"];
}
- (CGRect)bx_frame:(BOOL)visible {
    if ([self isKindOfClass:XCUIApplication.class]) return UIScreen.mainScreen.bounds;
    NSDictionary *info=[self bx_lookup];
    NSArray *r=visible && info[@"visibleFrame"] ? info[@"visibleFrame"] : info[@"frame"];
    return CGRectMake([r[0] doubleValue],[r[1] doubleValue],[r[2] doubleValue],[r[3] doubleValue]);
}
- (CGRect)frame { return [self bx_frame:NO]; }
- (BOOL)bx_hit:(BOOL)press {
    CGRect rect=[self bx_frame:YES];
    if (CGRectIsEmpty(rect)) return NO;
    if (!press && [_role isEqualToString:@"scrollView"]) return self.enabled;
    NSString *key=self.identifier;
    return bx_ui_control(CGRectGetMidX(rect),CGRectGetMidY(rect),key.length?key:nil,press);
}
- (BOOL)isHittable { return [self bx_hit:NO]; }
- (void)tap {
    if (![self bx_hit:YES])
        [NSException raise:@"XCUIElementNotHittable" format:@"Cannot tap %@", _key ?: _role];
}
- (CGFloat)normalizedSliderPosition { return [[self bx_lookup][@"position"] doubleValue]; }
- (void)adjustToNormalizedSliderPosition:(CGFloat)position {
    CGRect r=[self bx_frame:YES];
    NSString *key=self.identifier;
    if (![_role isEqualToString:@"slider"] || CGRectIsEmpty(r) ||
        !bx_ui_adjust(CGRectGetMidX(r),CGRectGetMidY(r),key.length?key:nil,position))
        [NSException raise:@"XCUIElementNotAdjustable" format:@"Cannot adjust %@",_key ?: _role];
}
- (void)bx_swipe:(int)dx y:(int)dy {
    CGRect r=[self bx_frame:YES];
    double x=CGRectGetMidX(r),y=CGRectGetMidY(r),w=r.size.width*.35*dx,h=r.size.height*.35*dy;
    if (CGRectIsEmpty(r) || !bx_ui_swipe(x-w,y-h,x+w,y+h))
        [NSException raise:@"XCUIElementNotHittable" format:@"Cannot swipe %@",_key ?: _role];
}
- (void)swipeUp { [self bx_swipe:0 y:-1]; }
- (void)swipeDown { [self bx_swipe:0 y:1]; }
- (void)swipeLeft { [self bx_swipe:-1 y:0]; }
- (void)swipeRight { [self bx_swipe:1 y:0]; }
- (void)typeText:(NSString *)text {
    if (![self isKindOfClass:XCUIApplication.class] && ![[self bx_lookup][@"focused"] boolValue])
        [NSException raise:@"XCUIElementNotFocused" format:@"Tap the text field before typing"];
    NSUInteger first=0;
    for (NSUInteger i=0;i<=text.length;++i) {
        unichar c=i<text.length?[text characterAtIndex:i]:0;
        if (c && c!='\b' && c!=127 && c!='\r' && c!='\n') continue;
        if ((i>first && !bx_ui_type([text substringWithRange:NSMakeRange(first,i-first)])) ||
            (i<text.length && (!c || !bx_ui_type([text substringWithRange:NSMakeRange(i,1)]))))
            [NSException raise:@"XCUIElementInputError" format:@"Cannot type into this field"];
        first=i+1;
    }
}
- (BOOL)bx_wait:(double)seconds for:(BOOL)expected {
    uint64_t until=bx_test_deadline(seconds);
    do {
        @autoreleasepool { if (self.exists==expected) return YES; }
    } while (bx_test_pump(until));
    return self.exists==expected;
}
- (BOOL)waitForExistenceWithTimeout:(double)t { return [self bx_wait:t for:YES]; }
- (BOOL)waitForNonExistenceWithTimeout:(double)t { return [self bx_wait:t for:NO]; }
@end
@implementation XCUIElementQuery
- (NSUInteger)count {
    NSUInteger count=0;
    for (NSDictionary *e in bx_ui_elements()) if (matches(e,_role,nil)) ++count;
    return count;
}
- (XCUIElement *)elementBoundByIndex:(NSUInteger)i {
    XCUIElement *item=[XCUIElement new];
    item.role=_role;
    item.index=i;
    return item;
}
- (XCUIElement *)firstMatch { return [self elementBoundByIndex:0]; }
- (XCUIElement *)objectForKeyedSubscript:(NSString *)key {
    XCUIElement *v=self.firstMatch;
    v.key=key;
    return v;
}
@end
@implementation XCUIApplication
- (BOOL)exists { return bx_ui_elements()!=nil; }
- (void)launch {
    if (!self.exists) [NSException raise:@"XCUIApplicationUnavailable" format:@"UI tests require --host"];
}
- (XCUIElementQuery *)bx_role:(NSString *)role {
    XCUIElementQuery *q=[XCUIElementQuery new];
    q.role=role;
    return q;
}
- (XCUIElementQuery *)textFields { return [self bx_role:@"textField"]; }
- (XCUIElementQuery *)secureTextFields { return [self bx_role:@"secureTextField"]; }
- (XCUIElementQuery *)buttons { return [self bx_role:@"button"]; }
- (XCUIElementQuery *)sliders { return [self bx_role:@"slider"]; }
- (XCUIElementQuery *)switches { return [self bx_role:@"switch"]; }
- (XCUIElementQuery *)scrollViews { return [self bx_role:@"scrollView"]; }
- (XCUIElementQuery *)staticTexts { return [self bx_role:@"text"]; }
- (XCUIElementQuery *)otherElements { return [self bx_role:@"view"]; }
@end
