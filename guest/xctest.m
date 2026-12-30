// Objective-C test discovery and execution run inside the ARM64 process.
#include <XCTest/XCTest.h>
#include <objc/runtime.h>
#include "test_access.h"
#include "guest.h"
extern long write(int,const void *,size_t);
extern const char *getenv(const char *);
extern void qsort(void *,size_t,size_t,int (*)(const void *,const void *));
extern NSString *bx_wait_expectations(NSArray *,double,BOOL);

@interface XCTest ()
@property(nonatomic,readwrite,copy) NSString *name;
@end
@implementation XCTest
@end

static NSString *const skip=@"BXTestSkipped", *const stop=@"BXStopTest";
void BXTestSkip(NSString *reason) {
    @throw [NSException exceptionWithName:skip reason:reason userInfo:nil];
}
void BXTestFailure(XCTestCase *test,const char *file,unsigned line,NSString *expression,NSString *details) {
    NSString *message=details.length?[NSString stringWithFormat:@"%@ - %@",expression,details]:expression;
    [test recordFailureWithDescription:message inFile:[NSString stringWithUTF8String:file] atLine:line expected:YES];
}
static BOOL output(NSDictionary *item) {
    NSData *data=[NSJSONSerialization dataWithJSONObject:item options:0 error:NULL];
    size_t n=data.length;
    const uint8_t *p=data.bytes;
    if (!n || write(1,"\nBX-XCTEST ",11)!=11) return NO;
    while (n) {
        long written=write(1,p,n);
        if (written<=0) return NO;
        p+=written;
        n-=written;
    }
    return write(1,"\n",1)==1;
}
// Bounded records share the existing result pipe. Profiles carry binary
// counters, so never interpret them as strings or guest-selected paths.
static char image;
static int write_profile(const void *data,size_t length) {
    static const char hex[]="0123456789abcdef";
    const uint8_t *src=data;
    char line[4096]="BX-COVERAGE A ";
    line[12]=image;
    while (length) {
        size_t n=14;
        while (length && n+2<sizeof line) {
            uint8_t byte=*src++;
            --length;
            line[n++]=hex[byte>>4];
            line[n++]=hex[byte&15];
        }
        line[n++]='\n';
        for (size_t start=0;start<n;) {
            long sent=write(1,line+start,n-start);
            if (sent<=0) return 0;
            start+=sent;
        }
    }
    return 1;
}
static int dump_profile(const char *symbol,char tag) {
    extern void *dlsym(void *,const char *);
    int (*dump)(int (*)(const void *,size_t))=dlsym((void *)-2,symbol);
    image=tag;
    return !dump || dump(write_profile);
}

@implementation XCTestCase {
    NSMutableArray *_failures, *_teardowns, *_expectations;
    NSString *_skipped;
}
- (instancetype)init {
    if ((self=[super init])) {
        _continueAfterFailure=YES;
        _failures=[NSMutableArray array];
        _teardowns=[NSMutableArray array];
        _expectations=[NSMutableArray array];
    }
    return self;
}
+ (void)setUp {}
+ (void)tearDown {}
- (void)setUp {}
- (void)tearDown {}
- (BOOL)setUpWithError:(NSError **)error { (void)error; return YES; }
- (BOOL)tearDownWithError:(NSError **)error { (void)error; return YES; }
- (void)addTeardownBlock:(void (^)(void))block {
    if (block) [_teardowns addObject:[block copy]];
}
- (void)recordFailureWithDescription:(NSString *)message inFile:(NSString *)path
                             atLine:(NSUInteger)line expected:(BOOL)expected {
    @synchronized(self) {
        [_failures addObject:@{@"message":message ?: @"Failure", @"file":path ?: @"",
                               @"line":@(line), @"expected":@(expected)}];
    }
    if (!_continueAfterFailure) @throw [NSException exceptionWithName:stop reason:message userInfo:nil];
}
- (void)bx_error:(NSString *)message {
    [self recordFailureWithDescription:message inFile:nil atLine:0 expected:NO];
}
- (XCTestExpectation *)expectationWithDescription:(NSString *)description {
    XCTestExpectation *e=[[XCTestExpectation alloc] initWithDescription:description];
    e.assertForOverFulfill=YES;
    [_expectations addObject:e];
    return e;
}
- (void)waitForExpectations:(NSArray *)items timeout:(double)timeout enforceOrder:(BOOL)order {
    NSString *failure=bx_wait_expectations(items,timeout,order);
    for (XCTestExpectation *e in items) [_expectations removeObjectIdenticalTo:e];
    if (failure) [self bx_error:failure];
}
- (void)waitForExpectations:(NSArray *)items timeout:(double)timeout {
    [self waitForExpectations:items timeout:timeout enforceOrder:NO];
}
- (void)waitForExpectationsWithTimeout:(double)timeout handler:(void (^)(NSError *))handler {
    NSArray *pending=_expectations;
    _expectations=[NSMutableArray array];
    NSString *failure=bx_wait_expectations(pending,timeout,NO);
    if (handler) handler(failure ? [NSError errorWithDomain:@"XCTestErrorDomain" code:1
                                              userInfo:@{@"NSLocalizedDescription":failure}]:nil);
    if (failure) [self bx_error:failure];
}
- (void)bx_caught:(id)e {
    BOOL old=_continueAfterFailure;
    _continueAfterFailure=YES;
    if ([e isKindOfClass:NSException.class]) {
        NSException *ex=e;
        if ([ex.name isEqualToString:skip]) _skipped=ex.reason ?: @"Skipped";
        else if (![ex.name isEqualToString:stop])
            [self bx_error:[NSString stringWithFormat:@"%@ - %@",ex.name,ex.reason]];
    } else [self bx_error:[NSString stringWithFormat:@"Uncaught exception %@",e]];
    _continueAfterFailure=old;
}
- (int)bx_run:(Method)method first:(BOOL)first last:(BOOL)last {
    uint64_t start=dispatch_time(DISPATCH_TIME_NOW,0);
    @try {
        if (first) [[self class] setUp];
        NSError *error=nil;
        if (![self setUpWithError:&error]) [self bx_error:error.localizedDescription ?: @"setUpWithError failed"];
        else {
            [self setUp];
            SEL sel=method_getName(method);
            ((void (*)(id,SEL))method_getImplementation(method))(self,sel);
        }
    } @catch (id e) { [self bx_caught:e]; }
    while (_teardowns.count) {
        NSUInteger i=_teardowns.count-1;
        void (^block)(void)=_teardowns[i];
        [_teardowns removeObjectAtIndex:i];
        @try { block(); } @catch (id e) { [self bx_caught:e]; }
    }
    @try { [self tearDown]; } @catch (id e) { [self bx_caught:e]; }
    @try {
        NSError *error=nil;
        if (![self tearDownWithError:&error]) [self bx_error:error.localizedDescription ?: @"tearDownWithError failed"];
    } @catch (id e) { [self bx_caught:e]; }
    if (last) @try { [[self class] tearDown]; } @catch (id e) { [self bx_caught:e]; }
    _continueAfterFailure=YES;
    if (_expectations.count && !_skipped) [self bx_error:@"Unwaited expectations"];
    uint64_t elapsed=dispatch_time(DISPATCH_TIME_NOW,0)-start;
    NSString *status=_failures.count?@"failed":_skipped?@"skipped":@"passed";
    if (!output(@{@"name":self.name,@"status":status,@"duration_ns":@(elapsed),
                  @"failures":_failures,@"reason":_skipped ?: @""})) return 2;
    return _failures.count?1:0;
}
@end

struct test_entry { Class cls; Method method; };
static int compare(const void *lhs,const void *rhs) {
    const struct test_entry *a=lhs,*b=rhs;
    int result=strcmp(class_getName(a->cls),class_getName(b->cls));
    return result?result:strcmp(sel_getName(method_getName(a->method)),sel_getName(method_getName(b->method)));
}
static BOOL match(const char *filter,const char *name) {
    if (!filter) return NO;
    for (const char *s=filter;*s;) {
        const char *end=strchr(s,':');
        size_t n=end?(size_t)(end-s):strlen(s);
        if (n && !strncmp(s,name,n) && (!name[n] || name[n]=='/')) return YES;
        if (!end) break;
        s=end+1;
    }
    return NO;
}
static NSString *title(Class c,Method m) {
    return [NSString stringWithFormat:@"%@/%@", NSStringFromClass(c), NSStringFromSelector(method_getName(m))];
}
int bx_xctest_run(void) {
    const char *mode=getenv("BX_XCTEST"), *only=getenv("BX_XCTEST_ONLY"), *omit=getenv("BX_XCTEST_SKIP");
    BOOL list=mode && !strcmp(mode,"list");
    unsigned count=0;
    Class *classes=objc_copyClassList(&count);
    struct test_entry *cases=NULL;
    size_t capacity=0,n=0;
    for (unsigned i=0;i<count;++i) @autoreleasepool {
        Class c=classes[i], base=XCTestCase.class, k=class_getSuperclass(c);
        while (k && k!=base) k=class_getSuperclass(k);
        if (!k) continue;
        for (k=c;k!=base;k=class_getSuperclass(k)) {
            unsigned num=0;
            Method *methods=class_copyMethodList(k,&num);
            for (unsigned j=0;j<num;++j) {
                Method m=methods[j];
                SEL sel=method_getName(m);
                const char *name=sel_getName(sel), *encoding=method_getTypeEncoding(m);
                if (strncmp(name,"test",4) || strchr(name,':') || !encoding || *encoding!='v' ||
                    class_getInstanceMethod(c,sel)!=m) continue;
                NSString *test=title(c,m);
                if ((only && !match(only,test.UTF8String)) || match(omit,test.UTF8String)) continue;
                if (n==capacity) {
                    if (n==65536) { free(methods); free(classes); free(cases); return 71; }
                    capacity=capacity?capacity*2:32;
                    void *array=realloc(cases,capacity*sizeof(*cases));
                    if (!array) { free(methods); free(classes); free(cases); return 71; }
                    cases=array;
                }
                cases[n++]=(struct test_entry){c,m};
            }
            free(methods);
        }
    }
    free(classes);
    if (n>1) qsort(cases,n,sizeof(*cases),compare);
    int result=0;
    for (size_t i=0;i<n;++i) @autoreleasepool {
        Class c=cases[i].cls;
        Method method=cases[i].method;
        NSString *name=title(c,method);
        if (list) {
            if (!output(@{@"name":name,@"status":@"discovered"})) { result=2; break; }
        } else {
            XCTestCase *test=[c new];
            test.name=name;
            int rc=[test bx_run:method first:!i || cases[i-1].cls!=c last:i+1==n || cases[i+1].cls!=c];
            if (rc>result) result=rc;
            if (rc==2) break;
        }
    }
    free(cases);
    if (!list && getenv("BX_XCTEST_COVERAGE") &&
        (!dump_profile("bx_app_profile",'A') || !dump_profile("bx_test_profile",'T'))) return 2;
    return result;
}
