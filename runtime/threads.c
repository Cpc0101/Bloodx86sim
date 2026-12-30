#define _GNU_SOURCE
#include "events.h"
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

// No guest pointer is ever dereferenced as a host pthread object. The
// runtime owns synchronization metadata, identified by guest address.
struct bx_mutex {
    struct bx_mutex *next;
    uint64_t addr;
    uint32_t owner;
    unsigned waiters, level, kind;
};

struct bx_once { struct bx_once *next; uint64_t addr; uint32_t owner; };

enum { WORKER_STACK = 512 << 10, TLS_FIRST = 32, TLS_DYNAMIC = 256 };

static void notify(struct bx_task *t) { pthread_cond_broadcast(&t->change); }
static void wait_for_change(struct bx_task *t) { pthread_cond_wait(&t->change, &t->gate); }

static void stop(struct bx_task *t, int status) {
    if (t->stopping) return;
    t->stopping = true;
    t->status = status;
    notify(t);
}

static void pages(struct bx_process *p, uint64_t addr, size_t len, bool map) {
    memset(p->pages + addr / BX_PAGE, map ? BX_R | BX_W | BX_PRESENT : 0, len / BX_PAGE);
    if (!map) madvise(p->ram + addr, len, MADV_DONTNEED);
}

static void register_thread(struct bx_process *p, unsigned slot) {
    p->slot = slot;
    p->task->thread[slot] = p;
    p->port = ++p->task->serial;
    p->tls = p->heap_end + BX_DARWIN_PAGE + (uint64_t)slot * BX_THREAD_STRIDE;
    pages(p, p->tls, BX_DARWIN_PAGE, true);
    uint64_t initial[] = {p->tls, p->tls + 128, 0, p->port};
    memcpy(p->ram + p->tls, initial, sizeof initial);
    p->cpu.tpidrro_el0 = p->tls;
    if (slot) {
        p->stack = p->tls + BX_TLV_SPACE + BX_EVENT_SPACE + 2 * BX_DARWIN_PAGE;
        pages(p, p->stack, p->stack_size, true);
        p->cpu.sp = p->stack + p->stack_size;
    }
}

int bx_task_begin(struct bx_process *p, struct bx_profile *profile) {
    struct bx_task *t = calloc(1, sizeof *t);
    if (!t) return -1;
    if (pthread_mutex_init(&t->gate, NULL)) { free(t); return -1; }
    if (pthread_cond_init(&t->change, NULL)) {
        pthread_mutex_destroy(&t->gate);
        free(t);
        return -1;
    }
    if (bx_storage_begin(t)) {
        pthread_cond_destroy(&t->change);
        pthread_mutex_destroy(&t->gate);
        free(t);
        return -1;
    }
    pthread_mutex_lock(&t->gate);
    p->task = t;
    p->host = pthread_self();
    t->serial = BX_TASK_PORT;
    t->started = bx_clock_ns(CLOCK_MONOTONIC);
    t->profile = profile;
    t->envp = p->cpu.x[2];
    register_thread(p, 0);
    return 0;
}

static void discard(struct bx_process *p) {
    struct bx_task *t = p->task;
    if (p->finished) pthread_join(p->host, NULL);
    t->thread[p->slot] = NULL;
    if (t->active == p) t->active = NULL;
    bx_free_exits(&p->tlv_exits);
    pages(p, p->tls, BX_DARWIN_PAGE + BX_TLV_SPACE + BX_EVENT_SPACE, false);
    pages(p, p->stack, p->stack_size, false);
    free(p);
}

int bx_task_end(struct bx_process *p, int code) {
    struct bx_task *t = p->task;
    if (!p->thread_exit) stop(t, code);
    while (t->workers) wait_for_change(t);
    bx_family_end(t, t->status);
    bx_jit_close(p);
    if (bx_sampler_close(p)) t->status = 126;
    bx_debug_close(t);
    for (unsigned i = 1; i < BX_THREADS; ++i)
        if (t->thread[i]) discard(t->thread[i]);
    while (t->mutexes) {
        struct bx_mutex *m = t->mutexes;
        t->mutexes = m->next;
        free(m);
    }
    bx_free_exits(&p->tlv_exits);
    bx_streams_close(t);
    t->status = bx_container_end(t, t->status);
    bx_storage_end(t);
    bx_ipc_close(t);
    bx_bus_end(t);
    bx_sems_end(t);
    bx_dispatch_end(t);
    bx_heap_close(t);
    p->cpu.insn_count += t->worker_insns;
    code = t->status;
    pthread_mutex_unlock(&t->gate);
    pthread_mutex_destroy(&t->gate);
    pthread_cond_destroy(&t->change);
    free(t);
    p->task = NULL;
    return code;
}

// The gate is released between bounded dispatches and while waiting for
// other guest threads. The guest memory slice is never borrowed twice.
int bx_schedule(struct bx_process *p) {
    struct bx_task *t = p->task;
    if (t->workers) {
        pthread_mutex_unlock(&t->gate);
        sched_yield();
        pthread_mutex_lock(&t->gate);
    }
    while (!t->stopping && p->suspended) wait_for_change(t);
    return t->stopping;
}

uint64_t bx_dispatch(struct bx_process *p, unsigned blocks) {
    if (p->task->active != p) {
        p->local.width = 0;
        p->task->active = p;
    }
    return bx_jit_dispatch(p, blocks);
}

struct bx_process *bx_find_thread(struct bx_process *p, uint64_t id, bool by_port) {
    for (unsigned i = 0; i < BX_THREADS; ++i) {
        struct bx_process *q = p->task->thread[i];
        if (q && (by_port ? q->port : q->tls) == id) return q;
    }
    return NULL;
}

static int destructors(struct bx_process *p) {
    // POSIX permits a destructor to repopulate its own key. Clear before
    // invoking the guest function, and bound the number of further passes.
    for (unsigned round = 0; round < 4; ++round) {
        bool ran = false;
        // Darwin visits dynamically allocated TSD before registered static keys.
        for (unsigned slot = TLS_FIRST; slot < BX_KEYS && !p->task->stopping; ++slot) {
            unsigned i = slot + TLS_DYNAMIC - TLS_FIRST;
            if (i >= BX_KEYS) i = i - BX_KEYS + TLS_FIRST;
            uint64_t fn = p->task->keys[i];
            if (!fn || fn == UINT64_MAX) continue;
            uint8_t *slot = p->ram + p->tls + 8 * i;
            uint64_t value, ignored;
            memcpy(&value, slot, 8);
            if (!value) continue;
            memset(slot, 0, 8);
            ran = true;
            int code = bx_callback(p, fn, value, 0, &ignored);
            if (code >= 0) return code;
        }
        if (!ran) break;
    }
    return -1;
}

static void *worker(void *arg) {
    struct bx_process *p = arg;
    struct bx_task *t = p->task;
    bool ready = blood_thread_enter() == 0;
    pthread_mutex_lock(&t->gate);
    int code = 126;
    if (ready) code = p->work.queue ? bx_perform_work(p) : bx_execute(p);
    if (p->cpu.exit_reason != BX_HALT && !p->thread_exit) stop(t, code);
    else if (!t->stopping) {
        int result = bx_tls_end(p);
        if (result < 0) result = destructors(p);
        if (result >= 0) stop(t, result);
    }
    t->worker_insns += p->cpu.insn_count;
    p->finished = true;
    --t->workers;
    notify(t);
    pthread_mutex_unlock(&t->gate);
    if (ready) blood_thread_leave();
    return NULL;
}

struct options { uint64_t signature, stack, detached; };
#define ATTR_MAGIC UINT64_C(0x425841545452)
static int attr_call(struct bx_process *p, enum call nr, uint64_t a, uint64_t b) {
    struct options opt;
    if (!bx_access(p, a, sizeof opt, BX_R | BX_W)) return 22;
    memcpy(&opt, p->ram + a, sizeof opt);
    if (nr == BX_pthread_attr_init) opt = (struct options){ATTR_MAGIC, WORKER_STACK, 0};
    else if (opt.signature != ATTR_MAGIC) return 22;
    else if (nr == BX_pthread_attr_destroy) memset(&opt, 0, sizeof opt);
    else if (nr == BX_pthread_attr_setstacksize) {
        if (b < BX_DARWIN_PAGE || b > BX_STACK) return 22;
        opt.stack = (b + BX_DARWIN_PAGE - 1) & -(uint64_t)BX_DARWIN_PAGE;
    } else if (nr == BX_pthread_attr_getstacksize) {
        if (!bx_access(p, b, 8, BX_W)) return 22;
        memcpy(p->ram + b, &opt.stack, 8);
        return 0;
    } else {
        if (b != 1 && b != 2) return 22;
        opt.detached = b == 2;
    }
    memcpy(p->ram + a, &opt, sizeof opt);
    return 0;
}

int bx_spawn(struct bx_process *p, uint64_t out, uint64_t attr, uint64_t start, uint64_t arg,
             const struct bx_work *work) {
    struct bx_task *t = p->task;
    struct options opt = {ATTR_MAGIC, WORKER_STACK, 0};
    if ((!work && !bx_access(p, out, 8, BX_W)) || (start & 3) || !bx_access(p, start, 4, BX_X)) return 22;
    if (attr) {
        if (!bx_access(p, attr, sizeof opt, BX_R)) return 22;
        memcpy(&opt, p->ram + attr, sizeof opt);
        if (opt.signature != ATTR_MAGIC || opt.stack < BX_DARWIN_PAGE ||
            opt.stack > BX_STACK || (opt.stack % BX_DARWIN_PAGE)) return 22;
    }
    unsigned i;
    for (i = 1; i < BX_THREADS; ++i) {
        struct bx_process *q = t->thread[i];
        if (q && q->finished && q->detached) discard(q);
        if (!t->thread[i]) break;
    }
    if (i == BX_THREADS || t->stopping) return 35;
    struct bx_process *q = aligned_alloc(_Alignof(struct bx_process), sizeof *q);
    if (!q) return 35;
    *q = (struct bx_process){
        .task = t, .api = p->api, .loader = p->loader, .ram = p->ram, .pages = p->pages, .size = p->size,
        .heap = p->heap, .heap_end = p->heap_end, .gateway = p->gateway,
        .stack_size = opt.stack, .engine = p->engine, .detached = !!opt.detached,
        .sigmask = p->sigmask, .local = {.fpcr = p->local.fpcr, .fpsr = p->local.fpsr}
    };
    if (work) { q->work = *work; q->detached = true; }
    register_thread(q, i);
    q->cpu.x[0] = arg;
    q->cpu.pc = start;
    if (pthread_create(&q->host, NULL, worker, q)) { discard(q); return 35; }
    ++t->workers;
    if (!work) memcpy(p->ram + out, &q->tls, 8);
    return 0;
}

static int join_thread(struct bx_process *p, struct bx_process *q, uint64_t out) {
    if (!q) return 3;
    if (q == p) return 11;
    if (!q->slot || q->joining || q->detached) return 22;
    q->joining = true;
    while (!p->task->stopping && !q->finished) wait_for_change(p->task);
    if (!q->finished) return 3;
    if (out) {
        if (!bx_access(p, out, 8, BX_W)) { q->joining = false; return 14; }
        memcpy(p->ram + out, q->cpu.x, 8);
    }
    discard(q);
    return 0;
}

static int mutex_call(struct bx_process *p, enum call nr, uint64_t addr, bool interruptible) {
    struct bx_task *t = p->task;
    if (!bx_access(p, addr, 4, BX_R | BX_W)) return 22;
    struct bx_mutex **slot = &t->mutexes;
    while (*slot && (*slot)->addr != addr) slot = &(*slot)->next;
    struct bx_mutex *m = *slot;
    if (nr == BX_pthread_mutex_destroy || nr == BX_pthread_mutex_init) {
        if (m && (m->owner || m->waiters)) return 16;
        if (m) { *slot = m->next; free(m); }
        if (nr == BX_pthread_mutex_init && p->cpu.x[1]) {
            uint64_t attr = bx_strip(p->cpu.x[1]), v[2];
            if (!bx_access(p, attr, sizeof v, BX_R)) return 22;
            memcpy(v, p->ram + attr, sizeof v);
            if (v[0] != ATTR_MAGIC || v[1] > 2) return 22;
            m = calloc(1, sizeof *m);
            if (!m) return 12;
            m->addr = addr;
            m->kind = v[1];
            *slot = m;
        }
        return 0;
    }
    if (nr == BX_pthread_mutex_unlock) {
        if (!m || m->owner != p->port) return 1;
        if (--m->level) return 0;
        m->owner = 0;
        if (m->waiters) notify(t);
        return 0;
    }
    if (!m) {
        m = calloc(1, sizeof *m);
        if (!m) return 12;
        *slot = m;
        m->addr = addr;
    }
    if (m->kind == 2 && m->owner == p->port) {
        if (m->level == UINT_MAX) return 35;
        ++m->level;
        return 0;
    }
    if (nr == BX_pthread_mutex_trylock && m->owner) return 16;
    if (m->owner == p->port) return 11;
    ++m->waiters;
    while (m->owner && !t->stopping) {
        if (interruptible && (p->pending & ~p->sigmask)) {
            --m->waiters;
            return 4;
        }
        bx_wait(p, NULL);
    }
    --m->waiters;
    if (t->stopping) return 4;
    m->owner = p->port;
    m->level = 1;
    return 0;
}

static int condition(struct bx_process *p, enum call nr, uint64_t a, uint64_t b, uint64_t c) {
    struct bx_task *t = p->task;
    if (!bx_access(p, a, 8, BX_R | BX_W)) return 22;
    if (nr == BX_pthread_cond_wait || nr == BX_pthread_cond_timedwait || nr == BX_pthread_cond_timedwait_relative_np) {
        struct timespec until = {0};
        if (nr != BX_pthread_cond_wait) {
            if (!bx_access(p, c, 16, BX_R)) return 14;
            memcpy(&until, p->ram + c, 16);
            if (until.tv_nsec < 0 || until.tv_nsec >= 1000000000) return 22;
            if (nr == BX_pthread_cond_timedwait_relative_np) {
                if (until.tv_sec < 0 || until.tv_sec > INT32_MAX) return 22;
                struct timespec now;
                clock_gettime(CLOCK_REALTIME, &now);
                until.tv_sec += now.tv_sec;
                until.tv_nsec += now.tv_nsec;
                if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
            }
        }
        int rc = mutex_call(p, BX_pthread_mutex_unlock, b, false);
        if (rc) return rc;
        p->waited_cond = a;
        while (p->waited_cond && !t->stopping && !rc && !(p->pending & ~p->sigmask)) {
            rc = bx_wait(p, nr == BX_pthread_cond_wait ? NULL : &until);
        }
        p->waited_cond = 0;
        // A signal can wake the wait, but the condition ABI guarantees
        // that the caller holds the mutex again before it resumes.
        int lock = mutex_call(p, BX_pthread_mutex_lock, b, false);
        return lock ? lock : rc == ETIMEDOUT ? 60 : rc;
    }
    for (unsigned i = 0; i < BX_THREADS; ++i) {
        struct bx_process *q = t->thread[i];
        if (!q || q->waited_cond != a) continue;
        if (nr == BX_pthread_cond_destroy || nr == BX_pthread_cond_init) return 16;
        q->waited_cond = 0;
        if (nr == BX_pthread_cond_signal) break;
    }
    notify(t);
    return 0;
}

static uint64_t key_call(struct bx_process *p, enum call nr, uint64_t a, uint64_t b) {
    struct bx_task *t = p->task;
    if (nr == BX_pthread_key_create) {
        if (!bx_access(p, a, 8, BX_W) || (b && !bx_access(p, b, 4, BX_X))) return 22;
        for (uint64_t i = TLS_DYNAMIC; i < BX_KEYS; ++i) {
            if (t->keys[i]) continue;
            t->keys[i] = b ? b : UINT64_MAX;
            memcpy(p->ram + a, &i, 8);
            return 0;
        }
        return 35;
    }
    if (nr == BX_pthread_key_init_np) {
        if (a < TLS_FIRST || a >= TLS_DYNAMIC || (b && ((b & 3) || !bx_access(p, b, 4, BX_X)))) return 22;
        t->keys[a] = b ? b : UINT64_MAX;
        return 0;
    }
    if (a >= BX_KEYS || !t->keys[a]) return nr == BX_pthread_getspecific ? 0 : 22;
    uint8_t *addr = p->ram + p->tls + 8 * a;
    if (nr == BX_pthread_getspecific) {
        uint64_t v;
        memcpy(&v, addr, 8);
        return v;
    }
    if (nr == BX_pthread_setspecific) memcpy(addr, &b, 8);
    else {
        for (int i = 0; i < BX_THREADS; ++i)
            if (t->thread[i]) memset(p->ram + t->thread[i]->tls + 8 * a, 0, 8);
        t->keys[a] = 0;
    }
    return 0;
}

// Guest ARM_THREAD_STATE64. Its layout ends after CPSR and a reserved word.
// Never expose the host memory base, pointers, or translation counters.
int bx_thread_state(struct bx_process *p, struct bx_process *q, bool set,
                        unsigned flavor, uint64_t buf, uint64_t count) {
    uint32_t words = flavor == 1 ? 70 : flavor == 6 ? 68 : flavor == 17 ? 132 : 0;
    uint32_t n = count;
    if (!words || !q || q->finished) return 4;
    if (!set) {
        if (!bx_access(p, count, 4, BX_R | BX_W)) return 4;
        memcpy(&n, p->ram + count, 4);
    }
    if (n < words || !bx_access(p, buf, words * 4, set ? BX_R : BX_W)) return 4;
    uint64_t data[66] = {0}, *packet = data;
    if (set) {
        if (!q->suspended || q == p) return 4;
        memcpy(data, p->ram + buf, words * 4);
    }
    if (flavor == 1) { // ARM_UNIFIED_THREAD_STATE
        uint64_t header = (UINT64_C(68) << 32) | 6;
        if (set && data[0] != header) return 4;
        data[0] = header;
        ++packet;
        flavor = 6;
    }
    if (flavor == 6) {
        if (set) {
            if ((packet[32] & 3) || !bx_access(p, packet[32], 4, BX_X)) return 4;
            memcpy(q->cpu.x, packet, sizeof q->cpu.x);
            q->cpu.sp = packet[31];
            q->cpu.pc = packet[32];
            q->cpu.nzcv = packet[33] & 0xf0000000u;
            q->local.width = 0;
        } else {
            memcpy(packet, q->cpu.x, sizeof q->cpu.x);
            packet[31] = q->cpu.sp;
            packet[32] = q->cpu.pc;
            packet[33] = q->cpu.nzcv;
        }
    } else {
        for (int i = 0; i < 32; ++i) {
            if (set) {
                q->cpu.v_lo[i] = packet[2 * i];
                q->cpu.v_hi[i] = packet[2 * i + 1];
            } else {
                packet[2 * i] = q->cpu.v_lo[i];
                packet[2 * i + 1] = q->cpu.v_hi[i];
            }
        }
        if (set) {
            q->local.fpsr = packet[64] & 0xf800009f;
            q->local.fpcr = (packet[64] >> 32) & 0x07f79f00;
        } else packet[64] = (uint64_t)q->local.fpcr << 32 | q->local.fpsr;
    }
    if (!set) {
        memcpy(p->ram + buf, data, words * 4);
        memcpy(p->ram + count, &words, 4);
    }
    return 0;
}

static int semaphore(struct bx_process *p, enum call nr, uint32_t a, uint64_t b) {
    struct bx_task *t = p->task;
    if (nr == BX_semaphore_create) {
        b = bx_strip(b);
        if (a != BX_TASK_PORT || !bx_access(p, b, 4, BX_W) || (int)p->cpu.x[3] < 0) return 4;
        for (unsigned i = 0; i < BX_SEMAPHORES; ++i) {
            if (t->sem[i].port) continue;
            t->sem[i].count = p->cpu.x[3];
            t->sem[i].port = ++t->serial;
            memcpy(p->ram + b, &t->sem[i].port, 4);
            return 0;
        }
        return 6;
    }
    if (nr == BX_semaphore_destroy) {
        if (a != BX_TASK_PORT) return 4;
        a = b;
    }
    struct bx_semaphore *s = NULL;
    for (unsigned i = 0; i < BX_SEMAPHORES; ++i)
        if (a && t->sem[i].port == a) s = t->sem + i;
    if (!s) return 4;
    if (nr == BX_semaphore_destroy) {
        s->port = 0;
        notify(t);
        return 0;
    }
    if (nr == BX_semaphore_wait || nr == BX_semaphore_timedwait) {
        if (s->count) { --s->count; return 0; }
        struct timespec until;
        if (nr == BX_semaphore_timedwait) {
            if ((b >> 32) >= 1000000000) return 4;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += (uint32_t)b;
            until.tv_nsec += b >> 32;
            if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
        }
        p->wait_sem = a;
        int rc = 0;
        while (!t->stopping && p->wait_sem && s->port == a && !rc && !(p->pending & ~p->sigmask))
            rc = bx_wait(p, nr == BX_semaphore_timedwait ? &until : NULL);
        bool interrupted = p->wait_sem && (p->pending & ~p->sigmask);
        bool timed_out = rc == ETIMEDOUT && p->wait_sem;
        p->wait_sem = 0;
        return s->port != a ? 37 : interrupted ? 14 : timed_out ? 49 : 0;
    }
    bool woke = false;
    for (unsigned i = 0; i < BX_THREADS; ++i) {
        struct bx_process *q = t->thread[i];
        if (!q || q->wait_sem != a) continue;
        q->wait_sem = 0;
        woke = true;
        if (nr == BX_semaphore_signal) break;
    }
    if (woke) notify(t);
    else if (nr == BX_semaphore_signal && s->count != UINT_MAX) ++s->count;
    return 0;
}

int bx_mask_call(struct bx_process *p, uint64_t how, uint64_t addr, uint64_t old) {
    uint32_t set, before = p->sigmask;
    if (old && !bx_access(p, old, 4, BX_W)) return 14;
    if (addr) {
        if (!bx_access(p, addr, 4, BX_R)) return 14;
        memcpy(&set, p->ram + addr, 4);
        if (how == 1) p->sigmask |= set;
        else if (how == 2) p->sigmask &= ~set;
        else if (how == 3) p->sigmask = set;
        else return 22;
        p->sigmask &= ~((1u << 8) | (1u << 16)); // SIGKILL and SIGSTOP
    }
    if (old) memcpy(p->ram + old, &before, 4);
    return 0;
}

static int once_call(struct bx_process *p, uint64_t addr, uint64_t fn, uint64_t *out) {
    struct bx_task *t = p->task;
    uint64_t done, result;
    for (;;) {
        if (!bx_access(p, addr, 16, BX_R | BX_W) || (fn & 3) || !bx_access(p, fn, 4, BX_X)) {
            *out = 22;
            return -1;
        }
        memcpy(&done, p->ram + addr + 8, 8);
        if (done == UINT64_MAX) return -1;
        struct bx_once *active = t->once;
        while (active && active->addr != addr) active = active->next;
        if (!active) break;
        if (active->owner == p->port) { *out = 11; return -1; }
        if (t->stopping) return t->status;
        bx_wait(p, NULL);
    }
    struct bx_once current = {t->once, addr, p->port};
    t->once = &current;
    int code = bx_callback(p, fn, 0, 0, &result);
    struct bx_once **slot = &t->once;
    while (*slot != &current) slot = &(*slot)->next;
    *slot = current.next;
    if (code < 0) {
        if (!bx_access(p, addr, 16, BX_W)) code = 139;
        else { done = UINT64_MAX; memcpy(p->ram + addr + 8, &done, 8); }
    }
    notify(t);
    return code;
}

static int attr_mutex(struct bx_process *p, enum call nr, uint64_t a, uint64_t b) {
    if (!bx_access(p, a, 16, BX_R | BX_W)) return 22;
    uint64_t v[2];
    memcpy(v, p->ram + a, sizeof v);
    if (nr == BX_pthread_mutexattr_init) {
        v[0] = ATTR_MAGIC;
        v[1] = 0;
    } else if (v[0] != ATTR_MAGIC) return 22;
    else if (nr == BX_pthread_mutexattr_destroy) v[0] = 0;
    else if (nr == BX_pthread_mutexattr_settype) {
        if (b > 2) return 22;
        v[1] = b;
    } else {
        if (!bx_access(p, b, 4, BX_W)) return 22;
        memcpy(p->ram + b, v + 1, 4);
        return 0;
    }
    memcpy(p->ram + a, v, sizeof v);
    return 0;
}

static int thread_info(struct bx_process *p, struct bx_process *q, unsigned flavor,
                       uint64_t ptr, uint64_t count) {
    if (!q || q->finished || !bx_access(p, count, 4, BX_R | BX_W)) return 4;
    uint32_t words, need;
    memcpy(&words, p->ram + count, 4);
    uint32_t info[10] = {0};
    if (flavor == 3) { // THREAD_BASIC_INFO
        need = 10;
        info[6] = q->suspended ? 2 : q->wait_sem || q->waited_cond ? 3 : 1;
        info[8] = q->suspended;
    } else if (flavor == 4) { // THREAD_IDENTIFIER_INFO
        need = 6;
        info[0] = q->port;
        memcpy(info + 2, &q->tls, 8);
    } else return 4;
    if (words < need || !bx_access(p, ptr, 4 * need, BX_W)) return 4;
    memcpy(p->ram + ptr, info, 4 * need);
    memcpy(p->ram + count, &need, 4);
    return 0;
}

int bx_thread_call(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_task *t = p->task;
    uint64_t *x = p->cpu.x;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]), c = bx_strip(x[2]);
    if (nr >= BX_pthread_mutexattr_init && nr <= BX_pthread_mutexattr_gettype)
        *out = attr_mutex(p, nr, a, b);
    else if (nr >= BX_pthread_attr_init && nr <= BX_pthread_attr_setdetachstate)
        *out = attr_call(p, nr, a, b);
    else if (nr >= BX_pthread_mutex_init && nr <= BX_pthread_mutex_unlock) {
        *out = mutex_call(p, nr, a, nr == BX_pthread_mutex_lock);
        if (*out == 4 && nr == BX_pthread_mutex_lock) bx_restart(p, true, out);
    }
    else if (nr >= BX_pthread_cond_init && nr <= BX_pthread_cond_signal)
        *out = condition(p, nr, a, b, c);
    else if (nr >= BX_pthread_key_create && nr <= BX_pthread_setspecific)
        *out = key_call(p, nr, a, x[1]);
    else if (nr >= BX_semaphore_create && nr <= BX_semaphore_signal_all)
        *out = semaphore(p, nr, a, x[1]);
    else {
        struct bx_process *q = bx_find_thread(p, a, nr == BX_pthread_from_mach_thread_np ||
                                             (nr >= BX_thread_suspend && nr <= BX_thread_info));
        switch (nr) {
        case BX_pthread_key_init_np: *out = key_call(p, nr, a, b); break;
        case BX_pthread_once: return once_call(p, a, b, out);
        case BX_pthread_setname_np: {
            const char *name = bx_string(p, a, sizeof p->name);
            if (!name) *out = 34;
            else memcpy(p->name, name, strlen(name) + 1);
            break;
        }
        case BX_pthread_getname_np:
            if (!q) *out = 3;
            else if (c <= strlen(q->name)) *out = 34;
            else if (!bx_access(p, b, strlen(q->name) + 1, BX_W)) *out = 14;
            else memcpy(p->ram + b, q->name, strlen(q->name) + 1);
            break;
        case BX_os_unfair_lock_lock: case BX_os_unfair_lock_unlock:
            if (mutex_call(p, nr == BX_os_unfair_lock_lock ? BX_pthread_mutex_lock : BX_pthread_mutex_unlock, a, false))
                return 134;
            break;
        case BX_os_unfair_lock_trylock: *out = !mutex_call(p, BX_pthread_mutex_trylock, a, false); break;
        case BX_thread_info: *out = thread_info(p, q, b, c, bx_strip(x[3])); break;
        case BX_pthread_create: *out = bx_spawn(p, a, b, c, x[3], NULL); break;
        case BX_pthread_join: *out = join_thread(p, q, b); break;
        case BX_pthread_detach:
            if (!q || !q->slot || q->detached || q->joining) *out = 22;
            else q->detached = true;
            break;
        case BX_pthread_exit: p->thread_exit = true; return 0;
        case BX_pthread_self: *out = p->tls; break;
        case BX_pthread_main_np: *out = !p->slot; break;
        case BX_pthread_equal: *out = a == b; break;
        case BX_pthread_get_stackaddr_np: *out = q ? q->stack + q->stack_size : 0; break;
        case BX_pthread_get_stacksize_np: *out = q ? q->stack_size : 0; break;
        case BX_pthread_mach_thread_np: *out = q ? q->port : 0; break;
        case BX_pthread_from_mach_thread_np: *out = q ? q->tls : 0; break;
        case BX_pthread_threadid_np: {
            if (!a) q = p;
            if (!q || !bx_access(p, b, 8, BX_W)) *out = 22;
            else { uint64_t id = q->port; memcpy(p->ram + b, &id, 8); }
            break;
        }
        case BX_mach_thread_self: *out = p->port; break;
        case BX_mach_port_deallocate:
            *out = bx_port_deallocate(p, a, b);
            break;
        case BX_thread_suspend: case BX_thread_resume:
            if (!q || q->finished) *out = 4;
            else if (nr == BX_thread_suspend) {
                if (q->suspended == UINT_MAX) *out = 5;
                else ++q->suspended;
            } else if (!q->suspended) *out = 5;
            else { --q->suspended; notify(t); }
            break;
        case BX_thread_get_state: case BX_thread_set_state:
            *out = bx_thread_state(p, q, nr == BX_thread_set_state, b, c, bx_strip(x[3]));
            break;
        case BX_pthread_yield_np: case BX_sched_yield: bx_schedule(p); break;
        case BX_sigprocmask: case BX_pthread_sigmask: *out = bx_mask_call(p, a, b, c); break;
        default: return 132;
        }
    }
    return -1;
}
