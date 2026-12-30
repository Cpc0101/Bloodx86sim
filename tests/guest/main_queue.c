#include "guest.h"
typedef void (^action)(void);
extern const char _dispatch_main_q, _dispatch_source_type_read;
extern void *dispatch_get_main_queue(void), *dispatch_get_global_queue(long, unsigned long);
extern void *dispatch_group_create(void);
extern void dispatch_async(void *, action), dispatch_sync(void *, action), dispatch_after(uint64_t, void *, action);
extern void dispatch_group_enter(void *), dispatch_group_leave(void *);
extern void dispatch_group_async(void *, void *, action), dispatch_group_notify(void *, void *, action);
extern void dispatch_main(void), dispatch_release(void *), dispatch_resume(void *);
extern void *dispatch_source_create(const void *, unsigned long, unsigned long, void *);
extern void dispatch_source_set_event_handler(void *, action), dispatch_source_cancel(void *);
extern int pthread_main_np(void), pipe(int *), puts(const char *);
extern uint64_t dispatch_time(uint64_t, int64_t);
extern int __bx_main_poll(uint64_t);
extern long write(int, const void *, unsigned long);
extern void exit(int) __attribute__((noreturn));
#define CHECK(x) do { if (!(x)) exit(__LINE__); } while (0)
static int sequence;
static _Thread_local int identity;
static void main_thread(void) {
    CHECK(pthread_main_np() && identity == 32);
}
int main(void) {
    void *q = dispatch_get_main_queue(), *group = dispatch_group_create();
    CHECK(q == &_dispatch_main_q && group && !__bx_main_poll(0));
    identity = 32;
    for (int i = 0; i < 300; ++i)
        dispatch_async(q, ^{ main_thread(); CHECK(sequence++ == i); });
    CHECK(!sequence);
    for (int i = 0; i < 300; ++i) CHECK(__bx_main_poll(0));
    CHECK(!__bx_main_poll(0) && sequence == 300);
    dispatch_group_enter(group);
    dispatch_group_notify(group, q, ^{
        main_thread();
        CHECK(sequence == 303);
        int fds[2];
        CHECK(!pipe(fds));
        int fd = fds[0], writer = fds[1];
        void *source = dispatch_source_create(&_dispatch_source_type_read, fd, 0, q);
        CHECK(source);
        dispatch_source_set_event_handler(source, ^{
            main_thread();
            char byte;
            CHECK(read(fd, &byte, 1) == 1 && byte == 'x');
            dispatch_source_cancel(source);
            dispatch_release(source);
            CHECK(!close(fd) && !close(writer));
            dispatch_after(dispatch_time(0, 2000000), q, ^{
                main_thread();
                puts("main queue: 300 FIFO, sync, group, source, timer");
                exit(0);
            });
        });
        dispatch_resume(source);
        CHECK(write(writer, "x", 1) == 1);
    });
    dispatch_group_async(group, q, ^{ main_thread(); CHECK(sequence++ == 300); });
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        CHECK(!pthread_main_np());
        dispatch_sync(q, ^{ main_thread(); CHECK(sequence++ == 301); });
        dispatch_async(q, ^{ main_thread(); CHECK(sequence++ == 302); dispatch_group_leave(group); });
    });
    dispatch_release(group);
    dispatch_main();
    return 90;
}
