#ifndef BX_DISPATCH_H
#define BX_DISPATCH_H
#include <stdint.h>
typedef void *dispatch_queue_t;
typedef uint64_t dispatch_time_t;
typedef void (^dispatch_block_t)(void);
typedef intptr_t dispatch_once_t;
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_USEC 1000ull
#define NSEC_PER_SEC 1000000000ull
#define DISPATCH_TIME_NOW ((dispatch_time_t)0)
#define DISPATCH_TIME_FOREVER ((dispatch_time_t)-1)
#define DISPATCH_QUEUE_SERIAL ((void *)0)
#define DISPATCH_QUEUE_PRIORITY_DEFAULT 0
dispatch_time_t dispatch_time(dispatch_time_t, int64_t);
dispatch_queue_t dispatch_get_main_queue(void);
dispatch_queue_t dispatch_get_global_queue(long, unsigned long);
dispatch_queue_t dispatch_queue_create(const char *, void *);
void dispatch_sync(dispatch_queue_t, dispatch_block_t);
void dispatch_async(dispatch_queue_t, dispatch_block_t);
void dispatch_once(dispatch_once_t *, dispatch_block_t);
void dispatch_after(dispatch_time_t, dispatch_queue_t, dispatch_block_t);
void dispatch_release(void *);
void dispatch_retain(void *);
typedef void *dispatch_semaphore_t;
typedef void *dispatch_source_t;
dispatch_semaphore_t dispatch_semaphore_create(long);
long dispatch_semaphore_wait(dispatch_semaphore_t, dispatch_time_t);
long dispatch_semaphore_signal(dispatch_semaphore_t);
extern const char _dispatch_source_type_timer;
#define DISPATCH_SOURCE_TYPE_TIMER (&_dispatch_source_type_timer)
void dispatch_source_set_timer(dispatch_source_t, dispatch_time_t, uint64_t, uint64_t);
extern const char _dispatch_source_type_proc, _dispatch_source_type_mach_recv, _dispatch_source_type_mach_send;
extern const char _dispatch_source_type_read, _dispatch_source_type_write;
#define DISPATCH_SOURCE_TYPE_PROC (&_dispatch_source_type_proc)
#define DISPATCH_SOURCE_TYPE_MACH_RECV (&_dispatch_source_type_mach_recv)
#define DISPATCH_SOURCE_TYPE_MACH_SEND (&_dispatch_source_type_mach_send)
#define DISPATCH_SOURCE_TYPE_READ (&_dispatch_source_type_read)
#define DISPATCH_SOURCE_TYPE_WRITE (&_dispatch_source_type_write)
#define DISPATCH_PROC_EXIT 0x80000000u
#define DISPATCH_MACH_SEND_DEAD 1u
dispatch_source_t dispatch_source_create(const void *, uintptr_t, unsigned long, dispatch_queue_t);
void dispatch_source_set_event_handler(dispatch_source_t, dispatch_block_t);
void dispatch_source_set_cancel_handler(dispatch_source_t, dispatch_block_t);
void dispatch_source_cancel(dispatch_source_t);
long dispatch_source_testcancel(dispatch_source_t);
uintptr_t dispatch_source_get_handle(dispatch_source_t);
unsigned long dispatch_source_get_data(dispatch_source_t);
void dispatch_activate(void *);
void dispatch_resume(void *);
void dispatch_suspend(void *);
#endif
