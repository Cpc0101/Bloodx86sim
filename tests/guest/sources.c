#include "guest.h"
typedef void (^action)(void);
extern const char _dispatch_source_type_read, _dispatch_source_type_write;
extern void *dispatch_queue_create(const char *, void *);
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_signal(void *), dispatch_semaphore_wait(void *, uint64_t);
extern uint64_t dispatch_time(uint64_t, int64_t);
extern void *dispatch_source_create(const void *, unsigned long, unsigned long, void *);
extern void dispatch_source_cancel(void *), dispatch_release(void *), dispatch_resume(void *);
extern void dispatch_source_set_event_handler(void *, action);
extern unsigned long dispatch_source_get_handle(void *), dispatch_source_get_data(void *);
extern int inet_pton(int, const char *, void *);
extern const char *inet_ntop(int, const void *, char *, unsigned);
extern int socketpair(int, int, int, int *);
extern long write(int, const void *, unsigned long);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

int main(void) {
    char bytes[16], addr[64];
    CHECK(inet_pton(2, "127.0.0.1", bytes) == 1);
    CHECK(inet_ntop(2, bytes, addr, sizeof addr) == addr && !strcmp(addr, "127.0.0.1"));
    CHECK(!inet_pton(2, "1.2.3.4.5", bytes));
    CHECK(inet_pton(30, "2001:db8::1", bytes) == 1);
    CHECK(!inet_ntop(30, bytes, addr, 1) && !inet_ntop(99, bytes, addr, sizeof addr));
    CHECK(inet_ntop(30, bytes, addr, sizeof addr) == addr && !strcmp(addr, "2001:db8::1"));
    int fd[2];
    CHECK(!socketpair(1, 1, 0, fd));
    void *q = dispatch_queue_create("pair", NULL);
    void *sema = dispatch_semaphore_create(0);
    void *reader = dispatch_source_create(&_dispatch_source_type_read, fd[0], 0, q);
    void *writer = dispatch_source_create(&_dispatch_source_type_write, fd[1], 0, q);
    CHECK(reader && writer && dispatch_source_get_handle(reader) == (unsigned)fd[0]);
    dispatch_release(q);
    int src = fd[0], dst = fd[1];
    __block int count = 0;
    dispatch_source_set_event_handler(reader, ^{
        char ch;
        if (dispatch_source_get_data(reader) == 1 && read(src, &ch, 1) == 1 && ch == 'a') ++count;
        // Replacing the handler must not release the running block early.
        dispatch_source_set_event_handler(reader, ^{
            char last;
            if (read(src, &last, 1) == 1 && last == 'b') ++count;
            dispatch_source_cancel(reader);
            dispatch_semaphore_signal(sema);
        });
        if (write(dst, "b", 1) == 1) ++count;
    });
    dispatch_source_set_event_handler(writer, ^{
        dispatch_source_cancel(writer);
        if (write(dst, "a", 1) == 1) ++count;
    });
    dispatch_resume(reader);
    dispatch_resume(writer);
    CHECK(!dispatch_semaphore_wait(sema, dispatch_time(0, 3000000000LL)));
    CHECK(count == 4);
    dispatch_release(writer);
    dispatch_release(reader);
    dispatch_release(sema);
    CHECK(!close(src) && !close(dst));
    return 0;
}
