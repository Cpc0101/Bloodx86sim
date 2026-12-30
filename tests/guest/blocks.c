#include "guest.h"

typedef void (^action)(void);
extern void dispatch_once(long *, action);
extern void *dispatch_group_create(void);
extern void dispatch_group_async(void *, void *, action);
extern long dispatch_group_wait(void *, uint64_t);
extern void *dispatch_queue_create(const char *, void *);
extern void dispatch_release(void *);
extern void dispatch_sync(void *, action);
extern void dispatch_after(uint64_t, void *, action);
extern uint64_t dispatch_time(uint64_t, int64_t);
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_signal(void *);
extern long dispatch_semaphore_wait(void *, uint64_t);
extern void *_Block_copy(const void *);
extern void _Block_release(const void *);

static int counter;
static long once;
static action make_action(int n) {
    __block int increment = n;
    action inner = ^{ counter += increment++; };
    return _Block_copy(^{ inner(); });
}

int main(void) {
    action saved = make_action(3);
    action second = _Block_copy(saved);
    saved();
    _Block_release(saved);
    second();
    _Block_release(second);
    if (counter != 7) return 1;
    void *q = dispatch_queue_create("guest", NULL);
    void *group = dispatch_group_create(), *sema = dispatch_semaphore_create(0);
    __block int sum = 0;
    for (int i = 1; i <= 12; i++) {
        dispatch_group_async(group, q, ^{
            dispatch_once(&once, ^{ counter++; });
            sum += i;
        });
    }
    if (dispatch_group_wait(group, dispatch_time(0, 5000000000LL))) return 2;
    if (sum != 78 || counter != 8) return 3;
    dispatch_sync(q, ^{ sum++; });
    dispatch_after(dispatch_time(0, 1000000), q, ^{ sum *= 2; dispatch_semaphore_signal(sema); });
    if (dispatch_semaphore_wait(sema, dispatch_time(0, 5000000000LL))) return 4;
    dispatch_release(sema);
    dispatch_release(group);
    dispatch_release(q);
    return sum == 158 ? 0 : 5;
}
