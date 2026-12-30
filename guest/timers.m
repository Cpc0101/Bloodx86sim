#include <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <objc/runtime.h>

extern int __bx_main_poll(uint64_t);
extern int pthread_key_create(uintptr_t *, void (*)(void *));
extern void *pthread_getspecific(uintptr_t);
extern int pthread_setspecific(uintptr_t, const void *);

NSRunLoopMode const NSDefaultRunLoopMode = @"kCFRunLoopDefaultMode";
NSRunLoopMode const NSRunLoopCommonModes = @"kCFRunLoopCommonModes";

// Wall dates are converted once when the timer is armed. Relative waits
// and the repeat cadence use the same monotonic clock as dispatch_time.
static uint64_t deadline(NSDate *date) {
    double t = date.timeIntervalSinceNow;
    if (t > 4e9) return DISPATCH_TIME_FOREVER;
    return dispatch_time(0, t > 0 ? (int64_t)(t * NSEC_PER_SEC) : 0);
}

@interface NSRunLoop (Timers)
- (void)bx_wake;
- (void)bx_remove:(NSTimer *)timer;
- (BOOL)bx_run:(NSRunLoopMode)mode until:(uint64_t)end;
@end

@implementation NSTimer {
    void (^_block)(NSTimer *);
    id _target;
    SEL _selector;
    NSDate *_fireDate;
    BOOL _firing, _valid;
    __weak NSRunLoop *_loop;
    NSMutableArray *_modes;
    uint64_t _due, _interval;
}
- (instancetype)initWithFireDate:(NSDate *)date interval:(double)t repeats:(BOOL)repeat
                           block:(void (^)(NSTimer *))block {
    if (!(self = [super init])) return nil;
    _timeInterval = repeat ? (t >= 1e-4 ? t : 1e-4) : 0;
    _interval = _timeInterval < 4e9 ? (uint64_t)(_timeInterval * NSEC_PER_SEC) : UINT64_MAX;
    _block = [block copy];
    _valid = YES;
    _fireDate = [date copy] ?: NSDate.date;
    _due = deadline(_fireDate);
    return self;
}
- (instancetype)initWithFireDate:(NSDate *)date interval:(double)t target:(id)target
                        selector:(SEL)sel userInfo:(id)info repeats:(BOOL)repeat {
    if ((self = [self initWithFireDate:date interval:t repeats:repeat block:nil])) {
        _target = target;
        _selector = sel;
        _userInfo = info;
    }
    return self;
}
+ (NSTimer *)timerWithTimeInterval:(double)t repeats:(BOOL)repeat block:(void (^)(NSTimer *))block {
    return [[self alloc] initWithFireDate:[NSDate dateWithTimeIntervalSinceNow:t]
                                interval:t repeats:repeat block:block];
}
+ (NSTimer *)scheduledTimerWithTimeInterval:(double)t repeats:(BOOL)repeat block:(void (^)(NSTimer *))block {
    NSTimer *timer = [self timerWithTimeInterval:t repeats:repeat block:block];
    [NSRunLoop.currentRunLoop addTimer:timer forMode:NSDefaultRunLoopMode];
    return timer;
}
+ (NSTimer *)timerWithTimeInterval:(double)t target:(id)target selector:(SEL)sel
                          userInfo:(id)info repeats:(BOOL)repeat {
    return [[self alloc] initWithFireDate:[NSDate dateWithTimeIntervalSinceNow:t]
                                interval:t target:target selector:sel userInfo:info repeats:repeat];
}
+ (NSTimer *)scheduledTimerWithTimeInterval:(double)t target:(id)target selector:(SEL)sel
                                  userInfo:(id)info repeats:(BOOL)repeat {
    NSTimer *timer = [self timerWithTimeInterval:t target:target selector:sel userInfo:info repeats:repeat];
    [NSRunLoop.currentRunLoop addTimer:timer forMode:NSDefaultRunLoopMode];
    return timer;
}
- (BOOL)isValid { @synchronized(NSRunLoop.class) { return _valid; } }
- (NSDate *)fireDate { @synchronized(NSRunLoop.class) { return _fireDate; } }
- (void)setFireDate:(NSDate *)date {
    @synchronized(NSRunLoop.class) {
        if (!_valid || !date) return;
        _fireDate = [date copy];
        _due = deadline(_fireDate);
        [_loop bx_wake];
    }
}
- (void)invalidate {
    @synchronized(NSRunLoop.class) {
        if (!_valid) return;
        _valid = NO;
        [_loop bx_remove:self];
        _loop = nil;
        _modes = nil;
        _block = nil;
        _target = nil;
        _userInfo = nil;
    }
}
// All registration and selection runs under a single recursive monitor.
// User callbacks always run outside it, even when they enter nested loops.
- (BOOL)bx_add:(NSRunLoop *)loop mode:(NSRunLoopMode)mode {
    NSRunLoop *owner = _loop;
    if (!_valid || (owner && owner != loop)) return NO;
    if (!owner) {
        _loop = loop;
        _modes = [NSMutableArray array];
    }
    for (NSString *m in _modes) if ([m isEqualToString:mode]) return NO;
    [_modes addObject:[mode copy]];
    return !owner;
}
- (uint64_t)bx_due:(NSRunLoopMode)mode {
    if (!_firing && _valid) {
        for (NSString *m in _modes) {
            if ([mode isEqualToString:m] ||
                ([m isEqualToString:NSRunLoopCommonModes] && [mode isEqualToString:NSDefaultRunLoopMode]))
                return _due;
        }
    }
    return UINT64_MAX;
}
- (void)bx_fireAt:(uint64_t)now {
    void (^block)(NSTimer *);
    id target;
    @synchronized(NSRunLoop.class) {
        if (!_valid || _firing || (now && now < _due)) return;
        _firing = YES;
        block = _block;
        target = _target;
        if (now && _interval) {
            // Skip missed beats without shifting the cadence after a slow handler.
            uint64_t delta = _interval - (now - _due) % _interval;
            _due = delta > UINT64_MAX - now ? UINT64_MAX : now + delta;
            _fireDate = [NSDate dateWithTimeIntervalSinceNow:(double)delta / NSEC_PER_SEC];
        }
    }
    @try {
        if (block) block(self);
        else if ([target respondsToSelector:_selector]) {
            IMP fn = class_getMethodImplementation(object_getClass(target), _selector);
            ((void (*)(id, SEL, NSTimer *))fn)(target, _selector, self);
        }
    } @finally {
        @synchronized(NSRunLoop.class) {
            if (!_interval) [self invalidate];
            _firing = NO;
        }
    }
}
- (void)fire { [self bx_fireAt:0]; }
@end

static void release_loop(void *ptr) {
    NSRunLoop *loop = (__bridge_transfer NSRunLoop *)ptr;
    (void)loop;
}

@implementation NSRunLoop {
    NSMutableArray *_timers;
    NSRunLoopMode _currentMode;
    BOOL _main, _waiting, _preferQueue;
    dispatch_semaphore_t _wake;
}
+ (NSRunLoop *)mainRunLoop {
    static NSRunLoop *loop;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        loop = [self new];
        loop->_main = YES;
    });
    return loop;
}
+ (NSRunLoop *)currentRunLoop {
    if (NSThread.isMainThread) return self.mainRunLoop;
    static uintptr_t key;
    static BOOL ready;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ ready = pthread_key_create(&key, release_loop) == 0; });
    if (!ready) return nil;
    NSRunLoop *loop = (__bridge NSRunLoop *)pthread_getspecific(key);
    if (!loop) {
        loop = [self new];
        loop->_wake = dispatch_semaphore_create(0);
        if (!loop->_wake) return nil;
        void *ref = (__bridge_retained void *)loop;
        if (pthread_setspecific(key, ref)) { release_loop(ref); return nil; }
    }
    return loop;
}
- (void)dealloc { if (_wake) dispatch_release(_wake); }
- (void)bx_wake {
    if (!_waiting) return;
    _waiting = NO;
    if (_main) dispatch_async(dispatch_get_main_queue(), ^{});
    else dispatch_semaphore_signal(_wake);
}
- (void)addTimer:(NSTimer *)timer forMode:(NSRunLoopMode)mode {
    if (!mode || !timer) return;
    @synchronized(NSRunLoop.class) {
        if ([timer bx_add:self mode:mode]) {
            if (!_timers) _timers = [NSMutableArray array];
            [_timers addObject:timer];
        }
        [self bx_wake];
    }
}
- (void)bx_remove:(NSTimer *)timer {
    [_timers removeObjectIdenticalTo:timer];
    [self bx_wake];
}
- (void)performBlock:(void (^)(void))block {
    if (!block) return;
    [self addTimer:[NSTimer timerWithTimeInterval:0 repeats:NO block:^(NSTimer *timer) {
        (void)timer;
        block();
    }] forMode:NSDefaultRunLoopMode];
}
- (NSTimer *)bx_next:(NSRunLoopMode)mode due:(uint64_t *)when {
    NSTimer *first = nil;
    *when = UINT64_MAX;
    for (NSTimer *timer in _timers) {
        uint64_t t = [timer bx_due:mode];
        if (t < *when) { *when = t; first = timer; }
    }
    return first;
}
- (NSDate *)limitDateForMode:(NSRunLoopMode)mode {
    @synchronized(NSRunLoop.class) {
        uint64_t due;
        return [self bx_next:mode due:&due].fireDate;
    }
}
- (NSRunLoopMode)currentMode { return _currentMode; }
- (BOOL)bx_run:(NSRunLoopMode)mode until:(uint64_t)end {
    if (!mode || self != NSRunLoop.currentRunLoop) return NO;
    NSRunLoopMode outer = _currentMode;
    _currentMode = mode;
    @try {
        if (_main && _preferQueue) {
            _preferQueue = NO;
            if (__bx_main_poll(0)) return YES;
        }
        for (;;) {
            uint64_t now, due;
            NSTimer *first;
            @synchronized(NSRunLoop.class) {
                first = [self bx_next:mode due:&due];
                now = dispatch_time(0, 0);
                _waiting = now < due && now < end;
            }
            if (due <= now) {
                _preferQueue = YES;
                [first bx_fireAt:now];
                return YES;
            }
            uint64_t until = due < end ? due : end;
            BOOL handled = NO;
            if (_main) handled = __bx_main_poll(until) != 0;
            else if (now < until) dispatch_semaphore_wait(_wake, until);
            @synchronized(NSRunLoop.class) { _waiting = NO; }
            if (handled) return YES;
            if (dispatch_time(0, 0) >= end && end < due) return NO;
        }
    } @finally {
        _currentMode = outer;
    }
}
- (BOOL)runMode:(NSRunLoopMode)mode beforeDate:(NSDate *)date {
    return [self bx_run:mode until:deadline(date)];
}
- (void)runUntilDate:(NSDate *)date {
    uint64_t end = deadline(date);
    while (dispatch_time(0, 0) < end)
        @autoreleasepool { if (![self bx_run:NSDefaultRunLoopMode until:end]) break; }
}
- (void)run { [self runUntilDate:NSDate.distantFuture]; }
@end

// UIApplication, expectation waits and explicit NSRunLoop callers see the
// same set of timers without adding a polling interval to the idle path.
BOOL __bx_loop_poll(uint64_t until) {
    return [NSRunLoop.currentRunLoop bx_run:NSDefaultRunLoopMode until:until];
}
