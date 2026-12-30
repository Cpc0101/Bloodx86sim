#ifndef BX_EVENTS_H
#define BX_EVENTS_H
#include "internal.h"
#include <time.h>

enum { BX_NS = 1000000000, BX_TIMER_TYPE = 256, BX_GLOBAL_QUEUE = 264, BX_READ_TYPE = 272, BX_WRITE_TYPE = 280,
       BX_MAIN_QUEUE = 288, BX_PROC_TYPE = 296, BX_MACH_SEND_TYPE = 304, BX_MACH_RECV_TYPE = 312 };
static inline uint64_t bx_clock_ns(clockid_t id) {
    struct timespec ts;
    if (clock_gettime(id, &ts)) return 0;
    return (uint64_t)ts.tv_sec * BX_NS + ts.tv_nsec;
}
static inline uint64_t bx_after_ns(uint64_t delta) {
    uint64_t now = bx_clock_ns(CLOCK_MONOTONIC);
    return delta > UINT64_MAX - now ? UINT64_MAX : now + delta;
}
static inline uint64_t bx_when(uint64_t point, clockid_t id) {
    uint64_t now = bx_clock_ns(id);
    return bx_after_ns(point > now ? point - now : 0);
}
static inline bool bx_deadline_elapsed(uint64_t deadline) {
    return deadline != UINT64_MAX && bx_clock_ns(CLOCK_MONOTONIC) >= deadline;
}
static inline int bx_event_wait(struct bx_process *p, uint64_t deadline) {
    if (deadline == UINT64_MAX) return bx_wait(p, NULL);
    uint64_t now = bx_clock_ns(CLOCK_MONOTONIC);
    if (now >= deadline) return 0;
    uint64_t delta = deadline - now;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += delta / BX_NS;
    ts.tv_nsec += delta % BX_NS;
    if (ts.tv_nsec >= BX_NS) { ++ts.tv_sec; ts.tv_nsec -= BX_NS; }
    return bx_wait(p, &ts);
}
#endif
