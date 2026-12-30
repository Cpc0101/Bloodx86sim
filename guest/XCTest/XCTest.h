// SDK-free Objective-C tests. Bundles are standard arm64 MH_BUNDLE images.
#ifndef BX_XCTEST_H
#define BX_XCTEST_H
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <dispatch/dispatch.h>
@class XCTestExpectation, XCUIElementQuery;

@interface XCTest : NSObject
@property(nonatomic,readonly,copy) NSString *name;
@end
@interface XCTestCase : XCTest
@property(nonatomic) BOOL continueAfterFailure;
+ (void)setUp;
+ (void)tearDown;
- (BOOL)setUpWithError:(NSError **)error;
- (void)setUp;
- (void)tearDown;
- (BOOL)tearDownWithError:(NSError **)error;
- (void)addTeardownBlock:(void (^)(void))block;
- (void)recordFailureWithDescription:(NSString *)message inFile:(NSString *)path
                             atLine:(NSUInteger)line expected:(BOOL)expected;
- (XCTestExpectation *)expectationWithDescription:(NSString *)description;
- (void)waitForExpectationsWithTimeout:(NSTimeInterval)timeout handler:(void (^)(NSError *))handler;
- (void)waitForExpectations:(NSArray *)expectations timeout:(NSTimeInterval)timeout;
- (void)waitForExpectations:(NSArray *)expectations timeout:(NSTimeInterval)timeout enforceOrder:(BOOL)order;
@end
@interface XCTestExpectation : NSObject
- (instancetype)initWithDescription:(NSString *)text;
@property(nonatomic,copy) NSString *expectationDescription;
@property(nonatomic) NSInteger expectedFulfillmentCount;
@property(nonatomic,getter=isInverted) BOOL inverted;
@property(nonatomic) BOOL assertForOverFulfill;
- (void)fulfill;
@end

void BXTestFailure(XCTestCase *test, const char *file, unsigned line, NSString *expression, NSString *details);
void BXTestSkip(NSString *reason);
#define BX_DETAILS(...) [NSString stringWithFormat:@"" __VA_ARGS__]
#define BX_FAIL(exp, ...) BXTestFailure(self,__FILE__,__LINE__,exp,BX_DETAILS(__VA_ARGS__))
#define BX_ASSERT(test, exp, ...) do { if (!(test)) BX_FAIL(exp,##__VA_ARGS__); } while (0)
#define XCTAssertTrue(x, ...) BX_ASSERT((x),@"XCTAssertTrue(" #x ")",##__VA_ARGS__)
#define XCTAssert(x, ...) XCTAssertTrue(x,##__VA_ARGS__)
#define XCTAssertFalse(x, ...) BX_ASSERT(!(x),@"XCTAssertFalse(" #x ")",##__VA_ARGS__)
#define XCTFail(...) BX_FAIL(@"XCTFail",##__VA_ARGS__)
#define XCTSkip(...) BXTestSkip(BX_DETAILS(__VA_ARGS__))
#define XCTSkipIf(x, ...) do { if (x) XCTSkip(__VA_ARGS__); } while (0)
#define XCTSkipUnless(x, ...) XCTSkipIf(!(x),##__VA_ARGS__)
#define XCTAssertNil(x, ...) BX_ASSERT((x)==nil,@"XCTAssertNil(" #x ")",##__VA_ARGS__)
#define XCTAssertNotNil(x, ...) BX_ASSERT((x)!=nil,@"XCTAssertNotNil(" #x ")",##__VA_ARGS__)
#define BX_COMPARE(x,op,y,...) BX_ASSERT((x) op (y),@"XCTAssert(" #x " " #op " " #y ")",##__VA_ARGS__)
#define XCTAssertEqual(x,y,...) BX_COMPARE(x,==,y,##__VA_ARGS__)
#define XCTAssertNotEqual(x,y,...) BX_COMPARE(x,!=,y,##__VA_ARGS__)
#define XCTAssertGreaterThan(x,y,...) BX_COMPARE(x,>,y,##__VA_ARGS__)
#define XCTAssertGreaterThanOrEqual(x,y,...) BX_COMPARE(x,>=,y,##__VA_ARGS__)
#define XCTAssertLessThan(x,y,...) BX_COMPARE(x,<,y,##__VA_ARGS__)
#define XCTAssertLessThanOrEqual(x,y,...) BX_COMPARE(x,<=,y,##__VA_ARGS__)
#define XCTAssertEqualWithAccuracy(x,y,d,...) BX_ASSERT(__builtin_fabs((double)(x)-(double)(y))<=(d), \
    @"XCTAssertEqualWithAccuracy(" #x ", " #y ", " #d ")",##__VA_ARGS__)
#define BX_OBJECTS(x,y,equal,...) do { id bx_a=(x), bx_b=(y); \
    BX_ASSERT((bx_a==bx_b || [bx_a isEqual:bx_b])==(equal), \
        @"XCTAssertObjects(" #x ", " #y ")",##__VA_ARGS__); } while (0)
#define XCTAssertEqualObjects(x,y,...) BX_OBJECTS(x,y,YES,##__VA_ARGS__)
#define XCTAssertNotEqualObjects(x,y,...) BX_OBJECTS(x,y,NO,##__VA_ARGS__)
#define XCTAssertThrows(x,...) do { BOOL caught=NO; @try { (void)(x); } @catch (id ex) { (void)ex; caught=YES; } \
    BX_ASSERT(caught,@"XCTAssertThrows(" #x ")",##__VA_ARGS__); } while (0)
#define XCTAssertNoThrow(x,...) do { @try { (void)(x); } @catch (id ex) { (void)ex; \
    BX_FAIL(@"XCTAssertNoThrow(" #x ")",##__VA_ARGS__); } } while (0)

extern NSString *const XCUIKeyboardKeyDelete;
extern NSString *const XCUIKeyboardKeyReturn;
@interface XCUIElement : NSObject
@property(nonatomic,readonly) BOOL exists;
@property(nonatomic,readonly,getter=isHittable) BOOL hittable;
@property(nonatomic,readonly,getter=isEnabled) BOOL enabled;
@property(nonatomic,readonly,getter=isSelected) BOOL selected;
@property(nonatomic,readonly,copy) NSString *identifier;
@property(nonatomic,readonly,copy) NSString *label;
@property(nonatomic,readonly) id value;
@property(nonatomic,readonly) CGRect frame;
@property(nonatomic,readonly) CGFloat normalizedSliderPosition;
- (void)adjustToNormalizedSliderPosition:(CGFloat)position;
- (void)swipeUp;
- (void)swipeDown;
- (void)swipeLeft;
- (void)swipeRight;
- (void)tap;
- (void)typeText:(NSString *)text;
- (BOOL)waitForExistenceWithTimeout:(NSTimeInterval)timeout;
- (BOOL)waitForNonExistenceWithTimeout:(NSTimeInterval)timeout;
@end
@interface XCUIElementQuery : NSObject
@property(nonatomic,readonly) NSUInteger count;
@property(nonatomic,readonly) XCUIElement *firstMatch;
- (XCUIElement *)elementBoundByIndex:(NSUInteger)i;
- (XCUIElement *)objectForKeyedSubscript:(NSString *)identifier;
@end
@interface XCUIApplication : XCUIElement
- (void)launch;
@property(nonatomic,readonly) XCUIElementQuery *buttons;
@property(nonatomic,readonly) XCUIElementQuery *sliders;
@property(nonatomic,readonly) XCUIElementQuery *switches;
@property(nonatomic,readonly) XCUIElementQuery *scrollViews;
@property(nonatomic,readonly) XCUIElementQuery *staticTexts;
@property(nonatomic,readonly) XCUIElementQuery *textFields;
@property(nonatomic,readonly) XCUIElementQuery *secureTextFields;
@property(nonatomic,readonly) XCUIElementQuery *otherElements;
@end
#endif
