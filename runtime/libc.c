#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

// Allocator metadata belongs to the host. A guest can modify the bytes of
// an allocation but cannot rewrite the list of valid allocation boundaries.
struct bx_chunk {
    struct bx_chunk *next;
    uint64_t addr, capacity, used;
};

static struct bx_chunk *live(struct bx_process *p, uint64_t ptr) {
    for (struct bx_chunk *c = p->task->chunks; c; c = c->next)
        if (c->addr == ptr && c->used) return c;
    return NULL;
}

static struct bx_chunk *split(struct bx_chunk *c, uint64_t n) {
    struct bx_chunk *tail = calloc(1, sizeof *tail);
    if (!tail) return NULL;
    tail->addr = c->addr + n;
    tail->capacity = c->capacity - n;
    tail->next = c->next;
    c->next = tail;
    c->capacity = n;
    return tail;
}

uint64_t bx_alloc(struct bx_process *p, uint64_t size, uint64_t alignment) {
    if (alignment < 16) alignment = 16;
    if (alignment > BX_HEAP || (alignment & (alignment - 1)) || size > BX_HEAP) return 0;
    if (!size) size = 1;
    uint64_t n = (size + 15) & ~UINT64_C(15);
    struct bx_chunk *c = p->task->chunks;
    uint64_t prefix = 0;
    for (; c; c = c->next) {
        if (c->used) continue;
        prefix = -c->addr & (alignment - 1);
        if (c->capacity >= n + prefix) break;
    }
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c) return 0;
        uint64_t bytes = n + (alignment > BX_DARWIN_PAGE ? alignment : 0);
        bytes = (bytes + BX_DARWIN_PAGE - 1) & -(uint64_t)BX_DARWIN_PAGE;
        uint64_t args[] = {0, bytes, BX_R | BX_W, 0x1002};
        if (bx_vm_trap(p, 197, args, &c->addr)) { free(c); return 0; }
        memset(p->pages + c->addr / BX_PAGE, BX_R | BX_W | BX_MANAGED | BX_PRESENT, bytes / BX_PAGE);
        c->capacity = bytes;
        struct bx_chunk **slot = &p->task->chunks;
        while (*slot && (*slot)->addr < c->addr) slot = &(*slot)->next;
        c->next = *slot;
        *slot = c;
        prefix = -c->addr & (alignment - 1);
    }
    if (prefix && !(c = split(c, prefix))) return 0;
    if (c->capacity > n && !split(c, n)) return 0;
    c->used = size;
    return c->addr;
}

int bx_release(struct bx_process *p, uint64_t addr) {
    if (!addr) return 0;
    struct bx_chunk *prev = NULL, *c = p->task->chunks;
    while (c && c->addr != addr) { prev = c; c = c->next; }
    if (!c || !c->used) return -1;
    // Zero unaligned edges, including sub-page frees. Return every interior
    // page without dirtying it or touching neighbouring allocations.
    uint64_t start = (c->addr + BX_PAGE - 1) & -(uint64_t)BX_PAGE;
    uint64_t end = (c->addr + c->capacity) & -(uint64_t)BX_PAGE;
    if (start >= end || madvise(p->ram + start, end - start, MADV_DONTNEED)) {
        memset(p->ram + c->addr, 0, c->capacity);
    } else {
        memset(p->ram + c->addr, 0, start - c->addr);
        memset(p->ram + end, 0, c->addr + c->capacity - end);
    }
    c->used = 0;
    if (prev && !prev->used && prev->addr + prev->capacity == addr) {
        prev->capacity += c->capacity;
        prev->next = c->next;
        free(c);
        c = prev;
    }
    if (c->next && !c->next->used && c->addr + c->capacity == c->next->addr) {
        struct bx_chunk *next = c->next;
        c->capacity += next->capacity;
        c->next = next->next;
        free(next);
    }
    return 0;
}

void bx_heap_close(struct bx_task *t) {
    while (t->chunks) {
        struct bx_chunk *c = t->chunks;
        t->chunks = c->next;
        free(c);
    }
}

static uint64_t environment(struct bx_process *p, const char *key) {
    size_t n = strlen(key);
    if (!n || strchr(key, '=')) return 0;
    uint64_t pos = p->task->envp;
    for (int i = 0; i < 65536 && bx_access(p, pos, 8, BX_R); ++i, pos += 8) {
        uint64_t var;
        memcpy(&var, p->ram + pos, 8);
        if (!var) break;
        const char *v = bx_string(p, var, SIZE_MAX);
        if (v && !strncmp(v, key, n) && v[n] == '=') return var + n + 1;
    }
    return 0;
}

static int guest_clock(unsigned id, struct timespec *ts) {
    clockid_t host;
    switch (id) {
    case 0: host = CLOCK_REALTIME; break;
    case 4: case 5: host = CLOCK_MONOTONIC_RAW; break;
    case 6: case 7: host = CLOCK_BOOTTIME; break;
    case 8: case 9: host = CLOCK_MONOTONIC; break;
    case 12: host = CLOCK_PROCESS_CPUTIME_ID; break;
    case 16: host = CLOCK_THREAD_CPUTIME_ID; break;
    default: return 22;
    }
    return clock_gettime(host, ts) ? 22 : 0;
}

int bx_delay(struct bx_process *p, struct timespec ts, struct timespec *rem) {
    if (ts.tv_sec < 0 || ts.tv_sec > INT32_MAX || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000)
        return 22;
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += ts.tv_sec;
    end.tv_nsec += ts.tv_nsec;
    if (end.tv_nsec >= 1000000000) { end.tv_nsec -= 1000000000; ++end.tv_sec; }
    struct bx_task *t = p->task;
    while (!t->stopping) {
        int rc = bx_wait(p, &end);
        if (rc == EINTR || (p->pending & ~p->sigmask)) {
            if (rem) {
                struct timespec now;
                clock_gettime(CLOCK_REALTIME, &now);
                rem->tv_sec = end.tv_sec - now.tv_sec;
                rem->tv_nsec = end.tv_nsec - now.tv_nsec;
                if (rem->tv_nsec < 0) { --rem->tv_sec; rem->tv_nsec += 1000000000; }
                if (rem->tv_sec < 0) *rem = (struct timespec){0};
            }
            return 4;
        }
        if (rc == ETIMEDOUT) return 0;
        if (rc) return 22;
    }
    return 4;
}

int bx_libc_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]), n = x[2];
    struct timespec ts;
    const char *s;
    int error = 0;
    switch (nr) {
    case BX_malloc: *out = bx_alloc(p, x[0], 16); break;
    case BX_calloc:
        if (x[0] && x[1] > BX_HEAP / x[0]) break;
        *out = bx_alloc(p, x[0] * x[1], 16);
        if (*out) memset(p->ram + *out, 0, x[0] * x[1]);
        break;
    case BX_posix_memalign:
        if (!bx_access(p, a, 8, BX_W) || b < 8 || (b & (b - 1))) *out = 22;
        else {
            uint64_t ptr = bx_alloc(p, n, b);
            if (!ptr) *out = 12;
            else memcpy(p->ram + a, &ptr, 8);
        }
        break;
    case BX_realloc: {
        struct bx_chunk *c = live(p, a);
        if (a && !c) return 134;
        if (c && x[1] && x[1] <= c->capacity) { c->used = x[1]; *out = a; break; }
        *out = bx_alloc(p, x[1], 16);
        if (*out && c) {
            memcpy(p->ram + *out, p->ram + a, c->used < x[1] ? c->used : x[1]);
            bx_release(p, a);
        }
        break;
    }
    case BX_free: if (bx_release(p, a)) return 134; break;
    case BX_malloc_size: {
        struct bx_chunk *c = live(p, a);
        *out = c ? c->capacity : 0;
        break;
    }
    case BX_bzero:
        if (!bx_access(p, a, x[1], BX_W)) return 139;
        if (x[1]) memset(p->ram + a, 0, x[1]);
        break;
    case BX_getenv: case BX_atof:
        s = bx_string(p, a, SIZE_MAX);
        if (!s) return 139;
        if (nr == BX_getenv) *out = environment(p, s);
        else { double d = strtod(s, NULL); memcpy(p->cpu.v_lo, &d, 8); p->cpu.v_hi[0] = 0; }
        break;
    case BX_time: case BX_gettimeofday:
        clock_gettime(CLOCK_REALTIME, &ts);
        if (nr == BX_time) *out = ts.tv_sec;
        if (a) {
            size_t size = nr == BX_time ? 8 : 16;
            if (!bx_access(p, a, size, BX_W)) return 139;
            ts.tv_nsec /= 1000;
            memcpy(p->ram + a, &ts, size);
        }
        if (nr == BX_gettimeofday && b) {
            if (!bx_access(p, b, 8, BX_W)) return 139;
            memset(p->ram + b, 0, 8);
        }
        break;
    case BX_clock_gettime: case BX_clock_gettime_nsec_np:
        error = guest_clock(a, &ts);
        if (error) break;
        if (nr == BX_clock_gettime_nsec_np)
            *out = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        else {
            if (!bx_access(p, b, 16, BX_W)) return 139;
            memcpy(p->ram + b, &ts, 16);
        }
        break;
    case BX_nanosleep:
        if (!bx_access(p, a, 16, BX_R)) return 139;
        memcpy(&ts, p->ram + a, 16);
        error = bx_delay(p, ts, &ts);
        if (error == 4 && b) {
            if (!bx_access(p, b, sizeof ts, BX_W)) return bx_errno(p, out, 14);
            memcpy(p->ram + b, &ts, sizeof ts);
        }
        break;
    case BX_sleep: case BX_usleep: {
        uint64_t us = (uint32_t)a * (nr == BX_sleep ? UINT64_C(1000000) : 1);
        ts = (struct timespec){us / 1000000, (us % 1000000) * 1000};
        error = bx_delay(p, ts, &ts);
        if (nr == BX_sleep && error == 4) { *out = ts.tv_sec + !!ts.tv_nsec; return -1; }
        break;
    }
    case BX___error: *out = p->tls + 128; break;
    default: return 132;
    }
    if (error) return bx_errno(p, out, error);
    if (!*out && (nr == BX_malloc || nr == BX_calloc || nr == BX_realloc)) {
        int err = 12;
        memcpy(p->ram + p->tls + 128, &err, 4);
    }
    return -1;
}
