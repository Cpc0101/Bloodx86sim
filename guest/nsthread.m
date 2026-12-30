#include "objc_abi.h"
#include <dispatch/dispatch.h>
extern int pthread_main_np(void);
extern void *_Block_copy(const void *);
extern void _Block_release(const void *);
extern int pthread_create(uintptr_t *, void *, void *(*)(void *), void *);
extern int pthread_detach(uintptr_t);
extern int pthread_key_create(uintptr_t *, void (*)(void *));
extern int pthread_setspecific(uintptr_t, const void *);
extern void pthread_exit(void *) __attribute__((noreturn));
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

struct launch { NSThread *thread; void *pool; };
static uintptr_t key;
static bool ready;
@interface NSThread (Private)
- (void)complete;
@end

// The key destructor also runs on pthread_exit. It runs after the block
// has returned or abandoned its stack, but before the guest TLS is freed.
static void finish(void *ctx) {
    struct launch *entry = ctx;
    objc_autoreleasePoolPop(entry->pool);
    [entry->thread complete];
    [entry->thread release];
    free(entry);
}
__attribute__((constructor)) static void prepare(void) { ready = !pthread_key_create(&key, finish); }
static void *execute(void *ctx) {
    struct launch *entry = ctx;
    entry->pool = objc_autoreleasePoolPush();
    if (pthread_setspecific(key, entry)) { finish(entry); return NULL; }
    [entry->thread main];
    return NULL;
}
@implementation NSThread
+ (BOOL)isMainThread { return pthread_main_np() != 0; }
+ (void)detachNewThreadWithBlock:(void (^)(void))block {
    NSThread *thread = [[self alloc] initWithBlock:block];
    [thread start];
    [thread release];
}
+ (void)sleepForTimeInterval:(NSTimeInterval)t {
    if (!(t > 0)) return;
    dispatch_semaphore_t idle = dispatch_semaphore_create(0);
    if (!idle) return;
    dispatch_semaphore_wait(idle, t >= 4e9 ? DISPATCH_TIME_FOREVER : dispatch_time(0, (int64_t)(t * NSEC_PER_SEC)));
    dispatch_release(idle);
}
+ (void)sleepUntilDate:(NSDate *)date { [self sleepForTimeInterval:date.timeIntervalSinceNow]; }
- (instancetype)initWithBlock:(void (^)(void))block {
    if ((self = [super init])) _action = _Block_copy(block);
    return self;
}
- (void)start {
    unsigned initial = 0;
    if (!ready || !atomic_compare_exchange_strong(&_state, &initial, 1)) return;
    struct launch *entry = calloc(1, sizeof *entry);
    if (!entry) { atomic_store(&_state, 0); return; }
    entry->thread = [self retain];
    uintptr_t tid;
    if (pthread_create(&tid, NULL, execute, entry)) {
        free(entry);
        atomic_store(&_state, 0);
        [self release];
    } else pthread_detach(tid);
}
- (void)main { if (_action) _action(); }
- (void)complete { atomic_store(&_state, 2); }
- (BOOL)isExecuting { return atomic_load(&_state) == 1; }
- (BOOL)isFinished { return atomic_load(&_state) == 2; }
+ (void)exit { pthread_exit(NULL); }
- (void)dealloc {
    if (_action) _Block_release(_action);
    [super dealloc];
}
@end
