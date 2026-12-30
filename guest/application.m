// A single-window event loop. Commands arrive on stdin, not on a network
// listener. Both user input and dispatch timers run on the guest main thread.
#include "ui_internal.h"
#include "test_access.h"
extern void *dlsym(void *,const char *);
#include <objc/runtime.h>

extern BOOL __bx_loop_poll(uint64_t);
extern const char _dispatch_source_type_read;
extern void *dispatch_source_create(const void *,unsigned long,unsigned long,void *);
extern void dispatch_source_set_event_handler(void *,dispatch_block_t);
extern void dispatch_source_cancel(void *), dispatch_resume(void *);
extern char *getenv(const char *);
extern long write(int,const void *,size_t);
extern int *__error(void);
static UIApplication *application;
static UIWindow *window;
static BXDisplay *display;
static BOOL dirty,background,done;
static int result;
static uint64_t sequence;
static CGRect damage;
static unsigned dimension(const char *key,unsigned fallback) {
    const char *s=getenv(key);
    if (!s) return fallback;
    char *end;
    long value=strtol(s,&end,10);
    return value>0 && value<=4096 && !*end ? (unsigned)value : fallback;
}
@implementation UIScreen
+ (UIScreen *)mainScreen {
    static UIScreen *screen;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ screen=[UIScreen new]; });
    return screen;
}
- (CGRect)bounds {
    return CGRectMake(0,0,dimension("SIMULATOR_MAINSCREEN_WIDTH",390),dimension("SIMULATOR_MAINSCREEN_HEIGHT",844));
}
- (CGFloat)scale { return 1; }
@end

@implementation UIApplication
+ (UIApplication *)sharedApplication {
    if (!application) application=[self new];
    return application;
}
- (UIWindow *)keyWindow { return window; }
- (NSArray *)windows { return window ? @[window] : @[]; }
- (BOOL)sendAction:(SEL)action to:(id)target from:(id)sender forEvent:(UIEvent *)event {
    if (!action) return NO;
    if (!target) {
        for (UIResponder *v=sender; v; v=v.nextResponder)
            if ([v respondsToSelector:action]) { target=v; break; }
        if (!target && [window.rootViewController respondsToSelector:action]) target=window.rootViewController;
        if (!target && [_delegate respondsToSelector:action]) target=_delegate;
    }
    if (!target || ![target respondsToSelector:action]) return NO;
    IMP fn=class_getMethodImplementation(object_getClass(target),action);
    if (!fn) return NO;
    int args=0;
    for (const char *s=sel_getName(action); *s; ++s) if (*s==':') ++args;
    if (!args) ((void (*)(id,SEL))fn)(target,action);
    else if (args==1) ((void (*)(id,SEL,id))fn)(target,action,sender);
    else if (args==2) ((void (*)(id,SEL,id,id))fn)(target,action,sender,event);
    else return NO;
    return YES;
}
@end

void bx_request_rect(CGRect r) {
    if (CGRectIsEmpty(r)) return;
    damage=dirty?CGRectUnion(damage,r):r;
    dirty=YES;
}
void bx_request_frame(void) { bx_request_rect(UIScreen.mainScreen.bounds); }
void bx_set_window(UIWindow *w) {
    if (window!=w) window.hidden=YES;
    window=w;
    bx_request_frame();
}
static void emit(NSDictionary *obj) {
    NSData *data=[NSJSONSerialization dataWithJSONObject:obj options:0 error:NULL];
    const uint8_t *p=data.bytes;
    size_t n=data.length;
    if (!n) { done=YES; result=65; return; }
    while (n) {
        long sent=write(1,p,n);
        if (sent<=0) { done=YES; result=74; return; }
        n-=sent; p+=sent;
    }
    if (write(1,"\n",1)!=1) { done=YES; result=74; }
}
static BOOL redraw(void) {
    if (!dirty || background) return YES;
    [window layoutIfNeeded];
    dirty=NO;
    CGContextRef c=bx_begin(display);
    if (!c) return NO;
    UIGraphicsPushContext(c);
    CGContextSaveGState(c);
    CGContextClipToRect(c,CGRectIntegral(damage));
    CGContextSetRGBFillColor(c,1,1,1,1);
    CGContextFillRect(c,UIScreen.mainScreen.bounds);
    [window bx_render:c alpha:1 depth:0];
    CGContextRestoreGState(c);
    UIGraphicsPopContext();
    sequence=bx_present(display);
    return sequence!=0;
}
static void reply(NSString *event) {
    if (!redraw()) {
        emit(@{@"event":@"error",@"message":@"display submission failed"});
        result=74; done=YES;
        return;
    }
    if ([event isEqualToString:@"tree"]) {
        emit(@{@"event":event,@"seq":@(sequence),@"elements":bx_ui_elements() ?: @[]});
    } else {
        CGRect r=UIScreen.mainScreen.bounds;
        emit(@{@"event":event,@"seq":@(sequence),@"width":@(r.size.width),@"height":@(r.size.height),
               @"background":@(background)});
    }
}
NSArray *bx_ui_elements(void) {
    if (!window || background || !redraw()) return nil;
    NSMutableArray *elements=[NSMutableArray array];
    [window bx_elements:elements origin:CGPointZero clip:UIScreen.mainScreen.bounds depth:0];
    return elements;
}
static UIView *hit(long x,long y) {
    if (background || !window || !CGRectContainsPoint(UIScreen.mainScreen.bounds,CGPointMake(x,y))) return nil;
    CGPoint p=[window convertPoint:CGPointMake(x,y) fromView:nil];
    return [window hitTest:p withEvent:nil];
}
static UIControl *control(long x,long y,NSString *identifier) {
    UIView *view=hit(x,y);
    while (view && ![view isKindOfClass:UIControl.class]) view=view.superview;
    UIControl *c=(UIControl *)view;
    if (!c.enabled || (identifier && ![identifier isEqualToString:c.accessibilityIdentifier])) return nil;
    return c;
}
static BOOL track(UIControl *c,CGPoint start,CGPoint end,BOOL drag) {
    if (!c.enabled) return NO;
    c.highlighted=YES;
    [c sendActionsForControlEvents:UIControlEventTouchDown];
    CGPoint a=[c convertPoint:start fromView:nil],b=[c convertPoint:end fromView:nil];
    BOOL inside=[c pointInside:b withEvent:nil];
    if (drag && c.enabled && c.window==window)
        [c sendActionsForControlEvents:inside?UIControlEventTouchDragInside:
            UIControlEventTouchDragExit|UIControlEventTouchDragOutside];
    if (c.enabled && c.window==window) {
        if ([c isKindOfClass:UISwitch.class]) {
            UISwitch *s=(UISwitch *)c;
            [s bx_setOn:drag ? b.x>a.x : !s.on];
        } else if ([c isKindOfClass:UISlider.class]) {
            [(UISlider *)c bx_trackFrom:a to:b];
        } else if (inside && [c isKindOfClass:UITextField.class]) {
            [c becomeFirstResponder];
        }
    }
    c.highlighted=NO;
    if (!c.enabled || c.window!=window) [c sendActionsForControlEvents:UIControlEventTouchCancel];
    else if (!inside) [c sendActionsForControlEvents:UIControlEventTouchUpOutside];
    else [c sendActionsForControlEvents:UIControlEventTouchUpInside|
         ([c isKindOfClass:UITextField.class]?0:UIControlEventPrimaryActionTriggered)];
    return YES;
}
BOOL bx_ui_control(long x,long y,NSString *identifier,BOOL press) {
    UIControl *c=control(x,y,identifier);
    if (!press) return c!=nil;
    CGPoint p=CGPointMake(x,y);
    return track(c,p,p,NO);
}
BOOL bx_ui_adjust(long x,long y,NSString *identifier,double position) {
    UIControl *c=control(x,y,identifier);
    if (!(position>=0 && position<=1) || ![c isKindOfClass:UISlider.class]) return NO;
    [(UISlider *)c bx_adjust:position];
    return YES;
}
BOOL bx_ui_swipe(long x,long y,long x2,long y2) {
    CGPoint start=CGPointMake(x,y),end=CGPointMake(x2,y2);
    if ((x==x2 && y==y2) || !CGRectContainsPoint(UIScreen.mainScreen.bounds,end)) return NO;
    CGPoint delta=CGPointMake(start.x-end.x,start.y-end.y);
    BOOL horizontal=__builtin_fabs(delta.x)>__builtin_fabs(delta.y);
    BOOL scrollable=NO;
    for (UIView *v=hit(x,y);v;v=v.superview) {
        if (horizontal && ([v isKindOfClass:UISlider.class] || [v isKindOfClass:UISwitch.class]))
            return track((UIControl *)v,start,end,YES);
        if ([v isKindOfClass:UIScrollView.class] && [(UIScrollView *)v isScrollEnabled]) {
            scrollable=YES;
            if ([(UIScrollView *)v bx_dragBy:delta]) return YES;
        }
    }
    return scrollable;
}
BOOL bx_ui_type(NSString *value) {
    UIResponder *current=bx_first_responder();
    return !background && [current isKindOfClass:UITextField.class] &&
        [(UITextField *)current window]==window && [(UITextField *)current bx_type:value];
}
static void active(BOOL value) {
    id<UIApplicationDelegate> d=application.delegate;
    if (value==!background) return;
    background=!value;
    if (value) {
        if ([d respondsToSelector:@selector(applicationWillEnterForeground:)]) [d applicationWillEnterForeground:application];
        if ([d respondsToSelector:@selector(applicationDidBecomeActive:)]) [d applicationDidBecomeActive:application];
        bx_request_frame();
    } else {
        [window endEditing:YES];
        if ([d respondsToSelector:@selector(applicationWillResignActive:)]) [d applicationWillResignActive:application];
        if ([d respondsToSelector:@selector(applicationDidEnterBackground:)]) [d applicationDidEnterBackground:application];
    }
}
static void command(const char *line) {
    NSString *event=@"ack";
    if (!strcmp(line,"quit")) { done=YES; event=@"quit"; }
    else if (!strcmp(line,"tree")) event=@"tree";
    else if (!strcmp(line,"frame")) bx_request_frame();
    else if (!strcmp(line,"background")) active(NO);
    else if (!strcmp(line,"foreground")) active(YES);
    else if (!strcmp(line,"delete") || !strcmp(line,"return")) {
        if (!bx_ui_type(line[0]=='d'?@"\b":@"\n")) event=@"miss";
    } else if (!strncmp(line,"text ",5)) {
        NSString *value=[NSString stringWithUTF8String:line+5];
        if (!value.length || !bx_ui_type(value)) event=@"miss";
    }
    else if (!strncmp(line,"swipe ",6) || !strncmp(line,"adjust ",7)) {
        BOOL swipe=line[0]=='s';
        const char *start=line+(swipe?6:7);
        long args[4]={0};
        int n=swipe?4:3;
        for (int i=0;i<n;++i) {
            char *end;
            args[i]=strtol(start,&end,10);
            BOOL last=swipe && i+1==n;
            if (end==start || (last?*end!=0:(*end!=' ' || !end[1]))) {
                reply(@"invalid");
                return;
            }
            if (!last) start=end+1;
        }
        if (swipe) {
            if (!bx_ui_swipe(args[0],args[1],args[2],args[3])) event=@"miss";
        } else {
            NSString *key=[NSString stringWithUTF8String:start];
            if (!key.length || args[2]<0 || args[2]>1000000) event=@"invalid";
            else if (!bx_ui_adjust(args[0],args[1],key,args[2]/1000000.0)) event=@"miss";
        }
    }
    else if (!strncmp(line,"tap ",4) || !strncmp(line,"press ",6)) {
        BOOL named=line[0]=='p';
        const char *start=line+(named?6:4);
        char *sep, *end;
        long x=strtol(start,&sep,10);
        if (sep==start || *sep!=' ') event=@"invalid";
        else {
            long y=strtol(sep+1,&end,10);
            if (end==sep+1 || (named?(*end!=' ' || !end[1]):*end!=0)) event=@"invalid";
            else if (!bx_ui_control(x,y,named?[NSString stringWithUTF8String:end+1]:nil,YES)) event=@"miss";
        }
    } else event=@"invalid";
    reply(event);
}
static void receive(void) {
    static char line[4096+6];
    static size_t used;
    static BOOL bad;
    char bytes[512];
    long n=read(0,bytes,sizeof bytes);
    if (n<=0) {
        if (n<0 && *__error()==4) return;
        if (n<0) result=74;
        done=YES;
        return;
    }
    for (long i=0; i<n && !done; ++i) {
        if (bytes[i]=='\n') {
            if (used && line[used-1]=='\r') --used;
            line[used]=0;
            if (used>=256 && strncmp(line,"text ",5)) bad=YES;
            @autoreleasepool { command(bad?"":line); }
            used=0;
            bad=NO;
        } else if (!bytes[i] || used>=sizeof line-1) bad=YES;
        else line[used++]=bytes[i];
    }
}
static int run(id<UIApplicationDelegate> delegate) {
    if ([delegate respondsToSelector:@selector(application:didFinishLaunchingWithOptions:)] &&
        ![delegate application:application didFinishLaunchingWithOptions:nil]) return 1;
    if (!window) {
        emit(@{@"event":@"error",@"message":@"no key window after launch"});
        return 70;
    }
    if ([delegate respondsToSelector:@selector(applicationDidBecomeActive:)])
        [delegate applicationDidBecomeActive:application];
    if (getenv("BX_XCTEST")) {
        int (*run_tests)(void)=dlsym((void *)-2,"bx_xctest_run");
        if (!run_tests || !redraw()) return 70;
        int status=run_tests();
        active(NO);
        if ([delegate respondsToSelector:@selector(applicationWillTerminate:)]) [delegate applicationWillTerminate:application];
        return status;
    }
    reply(@"ready");
    if (done) return result;
    void *source=dispatch_source_create(&_dispatch_source_type_read,0,0,dispatch_get_main_queue());
    if (!source) return 71;
    dispatch_source_set_event_handler(source,^{ receive(); });
    dispatch_resume(source);
    while (!done) @autoreleasepool {
        __bx_loop_poll(DISPATCH_TIME_FOREVER);
        if (!done && dirty && !background) reply(@"frame");
    }
    dispatch_source_cancel(source);
    dispatch_release(source);
    active(NO);
    if ([delegate respondsToSelector:@selector(applicationWillTerminate:)]) [delegate applicationWillTerminate:application];
    return result;
}
int UIApplicationMain(int argc,char **argv,NSString *principal,NSString *delegateName) {
    (void)argc; (void)argv;
    @autoreleasepool {
        Class cls=principal ? NSClassFromString(principal) : UIApplication.class;
        Class type=delegateName ? NSClassFromString(delegateName) : nil;
        if (!cls || !type) return 64;
        application=[cls sharedApplication];
        id<UIApplicationDelegate> delegate=[type new];
        application.delegate=delegate;
        CGRect bounds=UIScreen.mainScreen.bounds;
        display=bx_open_display(bounds.size.width,bounds.size.height);
        if (!display) {
            emit(@{@"event":@"error",@"message":@"could not initialize guest display"});
            return 74;
        }
        int code=run(delegate);
        application.delegate=nil;
        window=nil;
        application=nil;
        bx_close_display(display);
        display=NULL;
        return code;
    }
}
