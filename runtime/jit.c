#define _GNU_SOURCE
#include "loader.h"
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_COMPILERS = 8, QUEUE = 64 };

// A guest can offer a bounded slice of execution to a peer while it
// yields the task gate. The gate protects both the offer and the lifetime
// of this stack record. Only the leader touches guest state until all
// helpers have returned from their native, read-only cache snapshots.
struct slice {
    struct bx_process *process;
    unsigned budget;
    x64_jit_NativeResult result;
    bool assigned;
};

struct bx_jit {
    pthread_mutex_t lock;
    pthread_cond_t work, changed;
    pthread_t thread[MAX_COMPILERS];
    unsigned created, started, live;
    bool closing, parallel;
    uint64_t queue[QUEUE], ready[QUEUE];
    unsigned head, queued, busy, completed;
    struct slice *slices[MAX_COMPILERS], *offers[BX_THREADS];
    unsigned slices_pending, slices_left;
    x64_jit_NativeView view;
    struct bx_jit_metrics metrics;
};

static void run_slice(const struct bx_jit *j, struct slice *s) {
    struct bx_process *p = s->process;
    bloodx86_run_snapshot(&j->view, &p->cpu, &p->local, (uintptr_t)p->ram, p->pages,
                          p->size / BX_PAGE, (uintptr_t)p->pages, s->budget, &s->result);
}

static void *helper(void *arg) {
    struct bx_jit *j = arg;
    int ready = !blood_thread_enter();
    pthread_mutex_lock(&j->lock);
    ++j->started;
    j->live += ready;
    pthread_cond_broadcast(&j->changed);
    while (ready && !j->closing) {
        if (j->slices_pending) {
            struct slice *s = j->slices[--j->slices_pending];
            pthread_mutex_unlock(&j->lock);
            run_slice(j, s);
            pthread_mutex_lock(&j->lock);
            if (!--j->slices_left) pthread_cond_signal(&j->changed);
        } else if (j->queued) {
            uint64_t ticket = j->queue[j->head];
            j->head = (j->head + 1) % QUEUE;
            --j->queued;
            ++j->busy;
            pthread_mutex_unlock(&j->lock);
            bloodx86_compile_ticket(ticket);
            pthread_mutex_lock(&j->lock);
            --j->busy;
            j->ready[j->completed++] = ticket;
        } else {
            pthread_cond_wait(&j->work, &j->lock);
        }
    }
    pthread_mutex_unlock(&j->lock);
    if (ready) blood_thread_leave();
    return NULL;
}

// Opt in only to the Simulator HIGH_16_BIG_ADDRS convention. The
// dispatcher recognizes a resolved export, never a fixed address. Keep
// these probes inside the task gate while cache storage can be reclaimed.
static int objc_cache(struct bx_process *p, const char *layout) {
    if (strcmp(layout, "high16")) {
        fputs("blood arm64host: expected --objc-cache high16\n", stderr);
        return -1;
    }
    for (unsigned i = 1; i < p->loader->count; ++i) {
        struct bx_image *im = &p->loader->images[i];
        const char *path = im->id ? im->id : im->path;
        const char *leaf = strrchr(path, '/');
        leaf = leaf ? leaf+1 : path;
        if (strcmp(leaf, "libobjc.A.dylib") && strcmp(leaf, "libobjcMsgSend.dylib")) continue;
        uint64_t pc = bx_lookup(p->loader, im, "_objc_msgSend", false);
        if (pc && bx_access(p, pc, 4, BX_X) && bloodx86_engine_install_objc(p->engine, pc) == 1) {
            p->task->idle.objc_pc = pc;
            return 0;
        }
    }
    fputs("blood arm64host: executable libobjc _objc_msgSend export not found\n", stderr);
    return -1;
}

int bx_jit_init(struct bx_process *p, char **envp) {
    const char *idle = bx_env(envp, "BLOODX86SIM_TRIM_IDLE_MS");
    if (idle) {
        unsigned long ms = strtoul(idle, NULL, 10);
        if (!ms || ms > 86400000 || idle[strspn(idle, "0123456789")]) {
            fputs("blood arm64host: expected --trim-idle-ms in 1..86400000\n", stderr);
            return -1;
        }
        p->task->idle.interval = ms * 1000000;
    }
    const char *objc = bx_env(envp, "BLOODX86SIM_OBJC_CACHE");
    if (objc && objc_cache(p, objc)) return -1;
    const char *n = bx_env(envp, "BLOODX86SIM_COMPILERS");
    const char *parallel = bx_env(envp, "BLOODX86SIM_PARALLEL");
    if ((n && (*n < '0' || *n > '0' + MAX_COMPILERS || n[1])) ||
        (parallel && strcmp(parallel, "0") && strcmp(parallel, "1"))) {
        fputs("blood arm64host: expected COMPILERS=0..8 and PARALLEL=0|1\n", stderr);
        return -1;
    }
    unsigned workers = n ? *n - '0' : parallel && *parallel == '1';
    if (!workers) return 0;
    struct bx_jit *j = calloc(1, sizeof *j);
    if (!j) return -1;
    if (pthread_mutex_init(&j->lock, NULL)) goto fail;
    if (pthread_cond_init(&j->work, NULL)) goto lock;
    if (pthread_cond_init(&j->changed, NULL)) goto work;
    p->task->jit = j;
    j->parallel = (!parallel || *parallel == '1') && !p->task->profile->samples &&
                  !objc && !p->task->sampler && !bx_env(envp, "BLOODX86SIM_GDB");
    while (j->created < workers) {
        if (pthread_create(&j->thread[j->created], NULL, helper, j)) break;
        ++j->created;
    }
    pthread_mutex_lock(&j->lock);
    while (j->started < j->created) pthread_cond_wait(&j->changed, &j->lock);
    pthread_mutex_unlock(&j->lock);
    if (j->live == workers) return 0;
    bx_jit_close(p);
    fputs("blood arm64host: cannot start compiler workers\n", stderr);
    return -1;
work:
    pthread_cond_destroy(&j->work);
lock:
    pthread_mutex_destroy(&j->lock);
fail:
    free(j);
    return -1;
}

// Called under the task gate, never while a parallel native batch holds a
// borrowed code pointer. A compiler worker may still own a private ticket;
// the engine advances its generation before dropping the code pages.
void bx_jit_trim(struct bx_process *p) {
    struct bx_idle *idle = &p->task->idle;
    idle->deadline = UINT64_MAX; // re-arm only after actual guest execution
    x64_jit_EngineMemory before, after;
    int measured = bloodx86_engine_memory(p->engine, &before);
    if (!bloodx86_engine_trim_idle(p->engine)) return;
    ++idle->trims;
    idle->restore_objc = idle->objc_pc != 0;
    if (measured == 1 && bloodx86_engine_memory(p->engine, &after) == 1) {
        ++idle->measured;
        uint64_t warm = before.slab_resident + before.dispatch_resident;
        uint64_t cold = after.slab_resident + after.dispatch_resident;
        if (warm > cold) idle->reclaimed += warm - cold;
    }
}

void bx_jit_close(struct bx_process *p) {
    p->idle = p->task->idle;
    struct bx_jit *j = p->task->jit;
    if (!j) return;
    pthread_mutex_lock(&j->lock);
    j->closing = true;
    pthread_cond_broadcast(&j->work);
    pthread_mutex_unlock(&j->lock);
    for (unsigned i = 0; i < j->created; ++i) pthread_join(j->thread[i], NULL);
    // The engine is about to be destroyed. No need to make late code executable.
    for (unsigned i = 0; i < j->queued; ++i)
        bloodx86_discard_ticket(j->queue[(j->head + i) % QUEUE]);
    for (unsigned i = 0; i < j->completed; ++i) bloodx86_discard_ticket(j->ready[i]);
    pthread_cond_destroy(&j->changed);
    pthread_cond_destroy(&j->work);
    pthread_mutex_destroy(&j->lock);
    p->metrics = j->metrics;
    free(j);
    p->task->jit = NULL;
}

// No thread writes the page table or enters a guest ABI call during this
// interval. The leader holds the task gate until all native slices finish.
static uint64_t batch(struct bx_process *p, struct bx_jit *j, unsigned blocks) {
    struct bx_task *t = p->task;
    struct slice current = {.process = p, .budget = blocks};
    j->offers[p->slot] = &current;
    pthread_mutex_unlock(&t->gate);
    sched_yield();
    pthread_mutex_lock(&t->gate);
    j->offers[p->slot] = NULL;
    if (current.assigned) return current.result.blocks;
    if (p->suspended || t->stopping || p->pending || p->local.width) return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < BX_THREADS && count < j->live; ++i) {
        struct slice *s = j->offers[i];
        if (!s || s->assigned || s->process->suspended || s->process->pending ||
            s->process->local.width) continue;
        j->slices[count++] = s;
    }
    if (!count || bloodx86_engine_snapshot(p->engine, &j->view) != 1) return 0;

    pthread_mutex_lock(&j->lock);
    j->slices_pending = j->slices_left = count;
    pthread_cond_broadcast(&j->work);
    pthread_mutex_unlock(&j->lock);
    run_slice(j, &current);
    pthread_mutex_lock(&j->lock);
    while (j->slices_left) pthread_cond_wait(&j->changed, &j->lock);
    pthread_mutex_unlock(&j->lock);

    uint64_t ran = current.result.blocks, aot = current.result.aot;
    uint64_t chained = current.result.chained;
    unsigned productive = !!ran;
    for (unsigned i = 0; i < count; ++i) {
        struct slice *s = j->slices[i];
        s->assigned = true;
        productive += !!s->result.blocks;
        ran += s->result.blocks;
        aot += s->result.aot;
        chained += s->result.chained;
    }
    bloodx86_engine_account(p->engine, ran, aot, chained);
    if (productive > 1) {
        ++j->metrics.batches;
        j->metrics.parallel += ran;
    }
    // Context switching may cancel an exclusive reservation on ARM.
    t->active = NULL;
    return current.result.blocks;
}

uint64_t bx_jit_dispatch(struct bx_process *p, unsigned blocks) {
    struct bx_idle *idle = &p->task->idle;
    if (idle->interval) {
        idle->deadline = 0;
        if (idle->restore_objc) {
            if (!bx_access(p, idle->objc_pc, 4, BX_X) ||
                bloodx86_engine_install_objc(p->engine, idle->objc_pc) != 1) return 0;
            idle->restore_objc = false;
        }
    }
    struct bx_jit *j = p->task->jit;
    if (!j || !blocks)
        return bloodx86_engine_run_vcpu(p->engine, &p->cpu, &p->local, p->ram, p->size,
            (uintptr_t)p->ram, p->pages, p->size / BX_PAGE, (uintptr_t)p->pages, blocks);

    if (j->parallel && p->task->workers && !p->local.width) {
        uint64_t ran = batch(p, j, blocks);
        if (ran) return ran;
        while (p->suspended && !p->task->stopping)
            pthread_cond_wait(&p->task->change, &p->task->gate);
        if (p->task->stopping) {
            p->cpu.exit_reason = BX_NONE;
            return 1; // leave the loop at the scheduler's termination check
        }
        p->task->active = p;
    }

    uint64_t jobs[QUEUE + 1];
    pthread_mutex_lock(&j->lock);
    unsigned done = j->completed;
    memcpy(jobs, j->ready, done * sizeof(*jobs));
    j->completed = 0;
    unsigned free = QUEUE - j->busy - j->queued;
    pthread_mutex_unlock(&j->lock);
    if (done) {
        int rc = bloodx86_engine_publish(p->engine, jobs, done, p->ram, p->size,
                                        p->pages, p->size / BX_PAGE);
        if (rc < 0) return 0;
        j->metrics.published += rc;
    }

    uint64_t ran = bloodx86_engine_run_queued(p->engine, &p->cpu, &p->local,
        p->ram, p->size, (uintptr_t)p->ram, p->pages, p->size / BX_PAGE,
        (uintptr_t)p->pages, blocks, jobs, free + 1);
    if (jobs[0]) {
        pthread_mutex_lock(&j->lock);
        for (unsigned i = 0; i < jobs[0]; ++i) {
            j->queue[(j->head + j->queued) % QUEUE] = jobs[i + 1];
            ++j->queued;
        }
        j->metrics.submitted += jobs[0];
        pthread_cond_broadcast(&j->work);
        pthread_mutex_unlock(&j->lock);
    }
    return ran;
}
