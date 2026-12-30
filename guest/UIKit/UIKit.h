// Subset implemented by the SDK-free ARM64 compatibility libraries.
#ifndef BX_UIKIT_H
#define BX_UIKIT_H
#include <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
@class UIApplication, UIEvent, UIWindow, UIView, UIViewController, UIColor, UIFont, UITextField, UIScrollView;
@class UINavigationController, UINavigationItem, UINavigationBar, UIBarButtonItem;
typedef NSInteger UIViewContentMode;
enum { UIViewContentModeScaleToFill, UIViewContentModeScaleAspectFit, UIViewContentModeScaleAspectFill,
       UIViewContentModeRedraw, UIViewContentModeCenter, UIViewContentModeTop, UIViewContentModeBottom,
       UIViewContentModeLeft, UIViewContentModeRight, UIViewContentModeTopLeft, UIViewContentModeTopRight,
       UIViewContentModeBottomLeft, UIViewContentModeBottomRight };
typedef NSInteger UIImageOrientation;
enum { UIImageOrientationUp, UIImageOrientationDown, UIImageOrientationLeft, UIImageOrientationRight,
       UIImageOrientationUpMirrored, UIImageOrientationDownMirrored, UIImageOrientationLeftMirrored,
       UIImageOrientationRightMirrored };
typedef NSInteger NSTextAlignment;
enum { NSTextAlignmentLeft, NSTextAlignmentCenter, NSTextAlignmentRight, NSTextAlignmentJustified, NSTextAlignmentNatural };
typedef NSUInteger UIControlEvents;
enum { UIControlEventTouchDown=1, UIControlEventTouchDownRepeat=1<<1,
       UIControlEventTouchDragInside=1<<2, UIControlEventTouchDragOutside=1<<3,
       UIControlEventTouchDragEnter=1<<4, UIControlEventTouchDragExit=1<<5,
       UIControlEventTouchUpInside=1<<6, UIControlEventTouchUpOutside=1<<7,
       UIControlEventTouchCancel=1<<8, UIControlEventAllTouchEvents=0xfff,
       UIControlEventValueChanged=1<<12, UIControlEventPrimaryActionTriggered=1<<13,
       UIControlEventEditingDidBegin=1<<16, UIControlEventEditingChanged=1<<17,
       UIControlEventEditingDidEnd=1<<18, UIControlEventEditingDidEndOnExit=1<<19,
       UIControlEventAllEditingEvents=0xf0000, UIControlEventAllEvents=0xffffffffu };
typedef NSUInteger UIControlState;
enum { UIControlStateNormal=0, UIControlStateHighlighted=1, UIControlStateDisabled=2, UIControlStateSelected=4 };
typedef NSInteger UIButtonType;
enum { UIButtonTypeCustom, UIButtonTypeSystem };
typedef struct UIEdgeInsets { CGFloat top, left, bottom, right; } UIEdgeInsets;
extern const UIEdgeInsets UIEdgeInsetsZero;
static inline UIEdgeInsets UIEdgeInsetsMake(CGFloat t, CGFloat l, CGFloat b, CGFloat r) { return (UIEdgeInsets){t,l,b,r}; }
CGContextRef UIGraphicsGetCurrentContext(void);
void UIGraphicsPushContext(CGContextRef context);
void UIGraphicsPopContext(void);
void UIRectFill(CGRect rect);

@interface UIBezierPath : NSObject
+ (instancetype)bezierPath;
+ (instancetype)bezierPathWithRect:(CGRect)rect;
+ (instancetype)bezierPathWithOvalInRect:(CGRect)rect;
+ (instancetype)bezierPathWithRoundedRect:(CGRect)rect cornerRadius:(CGFloat)radius;
@property(nonatomic) CGFloat lineWidth;
- (void)moveToPoint:(CGPoint)point;
- (void)addLineToPoint:(CGPoint)point;
- (void)addCurveToPoint:(CGPoint)end controlPoint1:(CGPoint)c1 controlPoint2:(CGPoint)c2;
- (void)closePath;
- (void)removeAllPoints;
- (void)stroke;
- (void)fill;
@end
@interface UIColor : NSObject
+ (UIColor *)colorWithRed:(CGFloat)r green:(CGFloat)g blue:(CGFloat)b alpha:(CGFloat)a;
+ (UIColor *)colorWithWhite:(CGFloat)white alpha:(CGFloat)a;
+ (UIColor *)blackColor;
+ (UIColor *)whiteColor;
+ (UIColor *)clearColor;
+ (UIColor *)redColor;
+ (UIColor *)blueColor;
+ (UIColor *)systemBlueColor;
+ (UIColor *)labelColor;
+ (UIColor *)systemBackgroundColor;
- (UIColor *)colorWithAlphaComponent:(CGFloat)a;
- (BOOL)getRed:(CGFloat *)r green:(CGFloat *)g blue:(CGFloat *)b alpha:(CGFloat *)a;
- (void)setFill;
- (void)setStroke;
- (void)set;
@property(nonatomic,readonly) CGColorRef CGColor;
@end

typedef CGFloat UIFontWeight;
extern const UIFontWeight UIFontWeightRegular, UIFontWeightMedium, UIFontWeightSemibold, UIFontWeightBold;
@interface UIFont : NSObject
+ (UIFont *)systemFontOfSize:(CGFloat)size;
+ (UIFont *)systemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight;
+ (UIFont *)boldSystemFontOfSize:(CGFloat)size;
+ (UIFont *)monospacedDigitSystemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight;
@property(nonatomic,readonly) CGFloat pointSize;
@property(nonatomic,readonly) CGFloat lineHeight;
@end

@interface UIScreen : NSObject
+ (UIScreen *)mainScreen;
@property(nonatomic,readonly) CGFloat scale;
@property(nonatomic,readonly) CGRect bounds;
@end
@interface UIResponder : NSObject
@property(nonatomic,readonly) UIResponder *nextResponder;
@property(nonatomic,readonly) BOOL canBecomeFirstResponder;
@property(nonatomic,readonly) BOOL canResignFirstResponder;
@property(nonatomic,readonly) BOOL isFirstResponder;
- (BOOL)becomeFirstResponder;
- (BOOL)resignFirstResponder;
@end
@interface UIView : UIResponder
- (instancetype)initWithFrame:(CGRect)frame;
@property(nonatomic) CGRect frame;
@property(nonatomic) CGRect bounds;
@property(nonatomic) CGPoint center;
@property(nonatomic,readonly) UIEdgeInsets safeAreaInsets;
@property(nonatomic) CGFloat alpha;
@property(nonatomic,getter=isHidden) BOOL hidden;
@property(nonatomic,getter=isUserInteractionEnabled) BOOL userInteractionEnabled;
@property(nonatomic) BOOL clipsToBounds;
@property(nonatomic) UIViewContentMode contentMode;
@property(nonatomic) NSInteger tag;
@property(nonatomic,strong) UIColor *backgroundColor;
@property(nonatomic,strong) UIColor *tintColor;
@property(nonatomic,copy) NSString *accessibilityIdentifier;
@property(nonatomic,copy) NSString *accessibilityLabel;
@property(nonatomic,copy) NSString *accessibilityValue;
@property(nonatomic,readonly) NSArray *subviews;
@property(nonatomic,readonly) UIView *superview;
@property(nonatomic,readonly) UIWindow *window;
- (void)addSubview:(UIView *)child;
- (void)insertSubview:(UIView *)child atIndex:(NSInteger)index;
- (void)insertSubview:(UIView *)child aboveSubview:(UIView *)sibling;
- (void)insertSubview:(UIView *)child belowSubview:(UIView *)sibling;
- (void)exchangeSubviewAtIndex:(NSInteger)i withSubviewAtIndex:(NSInteger)j;
- (void)sendSubviewToBack:(UIView *)child;
- (void)willMoveToSuperview:(UIView *)view;
- (void)didMoveToSuperview;
- (void)didAddSubview:(UIView *)child;
- (void)willRemoveSubview:(UIView *)child;
- (void)removeFromSuperview;
- (void)bringSubviewToFront:(UIView *)child;
- (UIView *)viewWithTag:(NSInteger)tag;
- (BOOL)isDescendantOfView:(UIView *)ancestor;
- (BOOL)endEditing:(BOOL)force;
- (UIView *)hitTest:(CGPoint)point withEvent:(UIEvent *)event;
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent *)event;
- (CGPoint)convertPoint:(CGPoint)point fromView:(UIView *)view;
- (CGPoint)convertPoint:(CGPoint)point toView:(UIView *)view;
- (CGRect)convertRect:(CGRect)rect fromView:(UIView *)view;
- (CGRect)convertRect:(CGRect)rect toView:(UIView *)view;
- (void)setNeedsDisplay;
- (void)setNeedsDisplayInRect:(CGRect)rect;
- (void)setNeedsLayout;
- (void)layoutIfNeeded;
- (void)layoutSubviews;
- (void)drawRect:(CGRect)rect;
- (CGSize)sizeThatFits:(CGSize)size;
- (void)sizeToFit;
@end
@interface UIImage : NSObject
+ (instancetype)imageNamed:(NSString *)name;
+ (instancetype)imageWithContentsOfFile:(NSString *)path;
+ (instancetype)imageWithData:(NSData *)data;
+ (instancetype)imageWithData:(NSData *)data scale:(CGFloat)scale;
+ (instancetype)imageWithCGImage:(CGImageRef)image;
+ (instancetype)imageWithCGImage:(CGImageRef)image scale:(CGFloat)scale orientation:(UIImageOrientation)orientation;
- (instancetype)initWithContentsOfFile:(NSString *)path;
- (instancetype)initWithData:(NSData *)data;
- (instancetype)initWithData:(NSData *)data scale:(CGFloat)scale;
- (instancetype)initWithCGImage:(CGImageRef)image;
- (instancetype)initWithCGImage:(CGImageRef)image scale:(CGFloat)scale orientation:(UIImageOrientation)orientation;
@property(nonatomic,readonly) CGSize size;
@property(nonatomic,readonly) CGFloat scale;
@property(nonatomic,readonly) CGImageRef CGImage;
@property(nonatomic,readonly) UIImageOrientation imageOrientation;
- (void)drawInRect:(CGRect)rect;
- (void)drawAtPoint:(CGPoint)point;
@end
NSData *UIImagePNGRepresentation(UIImage *image);
void UIGraphicsBeginImageContext(CGSize size);
void UIGraphicsBeginImageContextWithOptions(CGSize size,BOOL opaque,CGFloat scale);
UIImage *UIGraphicsGetImageFromCurrentImageContext(void);
void UIGraphicsEndImageContext(void);

@interface UIImageView : UIView
- (instancetype)initWithImage:(UIImage *)image;
- (instancetype)initWithImage:(UIImage *)image highlightedImage:(UIImage *)highlighted;
@property(nonatomic,strong) UIImage *image;
@property(nonatomic,strong) UIImage *highlightedImage;
@property(nonatomic,getter=isHighlighted) BOOL highlighted;
@end

@interface UILabel : UIView
@property(nonatomic,copy) NSString *text;
@property(nonatomic,strong) UIColor *textColor;
@property(nonatomic,strong) UIFont *font;
@property(nonatomic) NSTextAlignment textAlignment;
- (void)drawTextInRect:(CGRect)rect;
@end
@interface UIControl : UIView
@property(nonatomic,getter=isEnabled) BOOL enabled;
@property(nonatomic,getter=isSelected) BOOL selected;
@property(nonatomic,getter=isHighlighted) BOOL highlighted;
@property(nonatomic,readonly) UIControlState state;
- (void)addTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)events;
- (void)removeTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)events;
- (void)sendActionsForControlEvents:(UIControlEvents)events;
@end
@interface UISwitch : UIControl
@property(nonatomic,getter=isOn) BOOL on;
@property(nonatomic,strong) UIColor *onTintColor;
@property(nonatomic,strong) UIColor *thumbTintColor;
- (void)setOn:(BOOL)on animated:(BOOL)animated;
@end
@interface UISlider : UIControl
@property(nonatomic) float minimumValue;
@property(nonatomic) float maximumValue;
@property(nonatomic) float value;
@property(nonatomic,getter=isContinuous) BOOL continuous;
@property(nonatomic,strong) UIColor *minimumTrackTintColor;
@property(nonatomic,strong) UIColor *maximumTrackTintColor;
@property(nonatomic,strong) UIColor *thumbTintColor;
- (void)setValue:(float)value animated:(BOOL)animated;
- (CGRect)trackRectForBounds:(CGRect)bounds;
- (CGRect)thumbRectForBounds:(CGRect)bounds trackRect:(CGRect)track value:(float)value;
@end
@protocol UIScrollViewDelegate <NSObject>
@optional
- (void)scrollViewDidScroll:(UIScrollView *)scrollView;
- (void)scrollViewWillBeginDragging:(UIScrollView *)scrollView;
- (void)scrollViewDidEndDragging:(UIScrollView *)scrollView willDecelerate:(BOOL)decelerate;
- (void)scrollViewDidEndScrollingAnimation:(UIScrollView *)scrollView;
@end
@interface UIScrollView : UIView
@property(nonatomic,weak) id<UIScrollViewDelegate> delegate;
@property(nonatomic) CGPoint contentOffset;
@property(nonatomic) CGSize contentSize;
@property(nonatomic) UIEdgeInsets contentInset;
@property(nonatomic,readonly) UIEdgeInsets adjustedContentInset;
@property(nonatomic,getter=isScrollEnabled) BOOL scrollEnabled;
@property(nonatomic,getter=isPagingEnabled) BOOL pagingEnabled;
@property(nonatomic,readonly,getter=isDragging) BOOL dragging;
@property(nonatomic,readonly,getter=isTracking) BOOL tracking;
@property(nonatomic,readonly,getter=isDecelerating) BOOL decelerating;
@property(nonatomic) BOOL showsVerticalScrollIndicator;
@property(nonatomic) BOOL showsHorizontalScrollIndicator;
- (void)setContentOffset:(CGPoint)offset animated:(BOOL)animated;
- (void)scrollRectToVisible:(CGRect)rect animated:(BOOL)animated;
@end
@protocol UIKeyInput <NSObject>
@property(nonatomic,readonly) BOOL hasText;
- (void)insertText:(NSString *)text;
- (void)deleteBackward;
@end
@protocol UITextFieldDelegate <NSObject>
@optional
- (BOOL)textFieldShouldBeginEditing:(UITextField *)textField;
- (void)textFieldDidBeginEditing:(UITextField *)textField;
- (BOOL)textFieldShouldEndEditing:(UITextField *)textField;
- (void)textFieldDidEndEditing:(UITextField *)textField;
- (BOOL)textField:(UITextField *)textField shouldChangeCharactersInRange:(NSRange)range
    replacementString:(NSString *)string;
- (BOOL)textFieldShouldReturn:(UITextField *)textField;
@end
typedef NSInteger UITextBorderStyle;
enum { UITextBorderStyleNone, UITextBorderStyleLine, UITextBorderStyleBezel, UITextBorderStyleRoundedRect };
@interface UITextField : UIControl <UIKeyInput>
@property(nonatomic,weak) id<UITextFieldDelegate> delegate;
@property(nonatomic,copy) NSString *text;
@property(nonatomic,copy) NSString *placeholder;
@property(nonatomic,strong) UIFont *font;
@property(nonatomic,strong) UIColor *textColor;
@property(nonatomic) NSTextAlignment textAlignment;
@property(nonatomic) UITextBorderStyle borderStyle;
@property(nonatomic,readonly,getter=isEditing) BOOL editing;
@property(nonatomic,getter=isSecureTextEntry) BOOL secureTextEntry;
@property(nonatomic) BOOL clearsOnBeginEditing;
- (CGRect)textRectForBounds:(CGRect)bounds;
- (CGRect)editingRectForBounds:(CGRect)bounds;
- (CGRect)placeholderRectForBounds:(CGRect)bounds;
@end
@interface UIButton : UIControl
+ (instancetype)buttonWithType:(UIButtonType)type;
@property(nonatomic,readonly) UILabel *titleLabel;
@property(nonatomic,readonly) NSString *currentTitle;
- (void)setTitle:(NSString *)title forState:(UIControlState)state;
- (void)setTitleColor:(UIColor *)color forState:(UIControlState)state;
- (NSString *)titleForState:(UIControlState)state;
@end
typedef NSInteger UIModalPresentationStyle;
enum { UIModalPresentationAutomatic=-2, UIModalPresentationFullScreen=0 };
@interface UIViewController : UIResponder
@property(nonatomic,readonly) UIView *viewIfLoaded;
@property(nonatomic,readonly,weak) UIViewController *parentViewController;
@property(nonatomic,readonly) NSArray *childViewControllers;
@property(nonatomic,readonly) UINavigationController *navigationController;
@property(nonatomic,readonly) UINavigationItem *navigationItem;
@property(nonatomic,readonly) UIViewController *presentedViewController;
@property(nonatomic,readonly) UIViewController *presentingViewController;
@property(nonatomic,readonly,getter=isBeingPresented) BOOL beingPresented;
@property(nonatomic,readonly,getter=isBeingDismissed) BOOL beingDismissed;
@property(nonatomic,readonly,getter=isMovingToParentViewController) BOOL movingToParentViewController;
@property(nonatomic,readonly,getter=isMovingFromParentViewController) BOOL movingFromParentViewController;
@property(nonatomic) UIModalPresentationStyle modalPresentationStyle;
- (void)addChildViewController:(UIViewController *)child;
- (void)removeFromParentViewController;
- (void)willMoveToParentViewController:(UIViewController *)parent;
- (void)didMoveToParentViewController:(UIViewController *)parent;
- (void)beginAppearanceTransition:(BOOL)appearing animated:(BOOL)animated;
- (void)endAppearanceTransition;
- (void)presentViewController:(UIViewController *)controller animated:(BOOL)animated completion:(void (^)(void))completion;
- (void)dismissViewControllerAnimated:(BOOL)animated completion:(void (^)(void))completion;
- (void)showViewController:(UIViewController *)controller sender:(id)sender;
@property(nonatomic,strong) UIView *view;
@property(nonatomic,copy) NSString *title;
@property(nonatomic,readonly,getter=isViewLoaded) BOOL viewLoaded;
- (void)loadView;
- (void)loadViewIfNeeded;
- (void)viewDidLoad;
- (void)viewWillAppear:(BOOL)animated;
- (void)viewDidAppear:(BOOL)animated;
- (void)viewWillDisappear:(BOOL)animated;
- (void)viewDidDisappear:(BOOL)animated;
- (void)viewWillLayoutSubviews;
- (void)viewDidLayoutSubviews;
@end
typedef NSInteger UIBarButtonItemStyle;
enum { UIBarButtonItemStylePlain=0, UIBarButtonItemStyleDone=2 };
typedef NSInteger UIBarButtonSystemItem;
enum { UIBarButtonSystemItemDone, UIBarButtonSystemItemCancel, UIBarButtonSystemItemEdit, UIBarButtonSystemItemSave,
       UIBarButtonSystemItemAdd, UIBarButtonSystemItemTrash=16, UIBarButtonSystemItemClose=24 };
@interface UIBarButtonItem : NSObject
- (instancetype)initWithTitle:(NSString *)title style:(UIBarButtonItemStyle)style target:(id)target action:(SEL)action;
- (instancetype)initWithBarButtonSystemItem:(UIBarButtonSystemItem)item target:(id)target action:(SEL)action;
@property(nonatomic,copy) NSString *title;
@property(nonatomic,copy) NSString *accessibilityIdentifier;
@property(nonatomic,getter=isEnabled) BOOL enabled;
@property(nonatomic,weak) id target;
@property(nonatomic) SEL action;
@property(nonatomic) UIBarButtonItemStyle style;
@end
@interface UINavigationItem : NSObject
- (instancetype)initWithTitle:(NSString *)title;
@property(nonatomic,copy) NSString *title;
@property(nonatomic,strong) UIBarButtonItem *leftBarButtonItem;
@property(nonatomic,strong) UIBarButtonItem *rightBarButtonItem;
@property(nonatomic,getter=hidesBackButton) BOOL hidesBackButton;
- (void)setHidesBackButton:(BOOL)hidden animated:(BOOL)animated;
- (void)setLeftBarButtonItem:(UIBarButtonItem *)item animated:(BOOL)animated;
- (void)setRightBarButtonItem:(UIBarButtonItem *)item animated:(BOOL)animated;
@end
@interface UINavigationBar : UIView
@property(nonatomic,strong) UIColor *barTintColor;
@property(nonatomic,readonly) UINavigationItem *topItem;
@property(nonatomic,readonly) UINavigationItem *backItem;
@property(nonatomic,readonly) NSArray *items;
@end
@protocol UINavigationControllerDelegate <NSObject>
@optional
- (void)navigationController:(UINavigationController *)controller willShowViewController:(UIViewController *)vc animated:(BOOL)animated;
- (void)navigationController:(UINavigationController *)controller didShowViewController:(UIViewController *)vc animated:(BOOL)animated;
@end
@interface UINavigationController : UIViewController
- (instancetype)initWithRootViewController:(UIViewController *)root;
@property(nonatomic,copy) NSArray *viewControllers;
@property(nonatomic,readonly) UIViewController *topViewController;
@property(nonatomic,readonly) UIViewController *visibleViewController;
@property(nonatomic,readonly) UINavigationBar *navigationBar;
@property(nonatomic,getter=isNavigationBarHidden) BOOL navigationBarHidden;
@property(nonatomic,weak) id<UINavigationControllerDelegate> delegate;
- (void)setNavigationBarHidden:(BOOL)hidden animated:(BOOL)animated;
- (void)pushViewController:(UIViewController *)controller animated:(BOOL)animated;
- (UIViewController *)popViewControllerAnimated:(BOOL)animated;
- (NSArray *)popToRootViewControllerAnimated:(BOOL)animated;
- (NSArray *)popToViewController:(UIViewController *)controller animated:(BOOL)animated;
- (void)setViewControllers:(NSArray *)controllers animated:(BOOL)animated;
@end
@interface UIWindow : UIView
@property(nonatomic,strong) UIViewController *rootViewController;
@property(nonatomic,readonly,getter=isKeyWindow) BOOL keyWindow;
- (void)makeKeyAndVisible;
@end
@protocol UIApplicationDelegate <NSObject>
@optional
@property(nonatomic,strong) UIWindow *window;
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options;
- (void)applicationDidBecomeActive:(UIApplication *)application;
- (void)applicationWillResignActive:(UIApplication *)application;
- (void)applicationDidEnterBackground:(UIApplication *)application;
- (void)applicationWillEnterForeground:(UIApplication *)application;
- (void)applicationWillTerminate:(UIApplication *)application;
@end
@interface UIApplication : UIResponder
+ (UIApplication *)sharedApplication;
@property(nonatomic,readonly) UIWindow *keyWindow;
@property(nonatomic,readonly) NSArray *windows;
@property(nonatomic,assign) id<UIApplicationDelegate> delegate;
- (BOOL)sendAction:(SEL)action to:(id)target from:(id)sender forEvent:(UIEvent *)event;
@end
int UIApplicationMain(int argc, char **argv, NSString *principal, NSString *delegate);
#endif
