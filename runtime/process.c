// Opt-in, bounded guest process trees. The standalone launcher owns every
// child. Guest pid arguments are lookup keys, never host wait/kill targets.
#define _GNU_SOURCE
#include "events.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MAX_CHILDREN = 32 };
struct mailbox {
    _Atomic uint32_t pending, fatal;
    _Atomic pid_t owner, pid;
    _Atomic uint64_t exited;
};
struct child { pid_t pid; int handle; uint64_t started; bool retired; };
struct bx_family {
    struct mailbox *shared, *inbox;
    struct child slots[MAX_CHILDREN];
    unsigned limit, depth;
    int subreaper;
};

int bx_family_begin(struct bx_process *p, char **env) {
    const char *count = bx_env(env, "BLOODX86SIM_CHILDREN");
    if (!count) return 0;
    char *end;
    unsigned long limit = strtoul(count, &end, 10);
    struct sigaction sa;
    if (p->api || *count < '0' || *count > '9' || *end || !limit || limit > MAX_CHILDREN ||
        p->task->jit || p->task->sampler || p->task->profile->samples ||
        bx_env(env, "BLOODX86SIM_GDB") || bx_env(env, "BLOODX86SIM_FRAME_RING") ||
        sigaction(SIGCHLD, NULL, &sa) || sa.sa_handler != SIG_DFL || (sa.sa_flags & SA_NOCLDWAIT)) {
        fputs("blood arm64host: --children requires 1..32, standalone execution, default SIGCHLD, "
              "no compiler workers, profiler, debugger or frame output\n", stderr);
        return -1;
    }
    int probe = syscall(SYS_pidfd_open, getpid(), 0);
    if (probe < 0 || syscall(SYS_pidfd_send_signal, probe, 0, NULL, 0)) {
        if (probe >= 0) close(probe);
        fputs("blood arm64host: --children requires Linux pidfd support\n", stderr);
        return -1;
    }
    close(probe);
    struct bx_family *f = calloc(1, sizeof *f);
    if (!f) return -1;
    f->limit = limit;
    f->shared = mmap(NULL, limit * sizeof *f->shared, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (f->shared == MAP_FAILED) { free(f); return -1; }
    // If an intermediate guest exits abruptly, a grandchild's death
    // signal terminates it and the launcher can reap its exact PID.
    if (limit > 1 && (prctl(PR_GET_CHILD_SUBREAPER, &f->subreaper) ||
                      prctl(PR_SET_CHILD_SUBREAPER, 1))) {
        munmap(f->shared, limit * sizeof *f->shared);
        free(f);
        return -1;
    }
    if (bx_bus_begin(p->task)) {
        if (limit > 1 && !f->subreaper) prctl(PR_SET_CHILD_SUBREAPER, 0);
        munmap(f->shared, limit * sizeof *f->shared);
        free(f);
        return -1;
    }
    p->task->family = f;
    return 0;
}

static void reap(pid_t pid) {
    int rc;
    do rc = waitpid(pid, NULL, 0); while (rc == -1 && errno == EINTR);
}

static void release_slot(struct bx_task *t, unsigned i) {
    struct bx_family *f = t->family;
    struct child *c = f->slots + i;
    if (!f->depth && c->pid) {
        for (unsigned k = 0; k < f->limit; ++k) {
            struct mailbox *m = f->shared + k;
            if (atomic_load(&m->owner) != c->pid) continue;
            pid_t pid = atomic_load(&m->pid);
            if (pid > 0) { reap(pid); bx_bus_leave(t, k + 1, pid, false); }
            atomic_store(&m->pid, 0);
            atomic_store(&m->owner, 0);
        }
    }
    if (c->pid && !c->retired) bx_bus_leave(t, i + 1, c->pid, false);
    if (c->pid && c->handle >= 0) close(c->handle);
    *c = (struct child){0};
    atomic_store(&f->shared[i].pid, 0);
    atomic_store(&f->shared[i].owner, 0);
}

// A failed posix_spawn has no waitable child. The failure is transmitted
// before guest code runs and the slot must be freed before reporting it.
void bx_spawn_failed(struct bx_process *p, pid_t pid) {
    struct bx_family *f = p->task->family;
    for (unsigned i = 0; i < f->limit; ++i)
        if (f->slots[i].pid == pid) {
            reap(pid);
            release_slot(p->task, i);
            return;
        }
}

void bx_family_end(struct bx_task *t, int code) {
    struct bx_family *f = t->family;
    if (!f) return;
    for (unsigned i = 0; i < f->limit; ++i) {
        struct child *c = f->slots + i;
        if (!c->pid) continue;
        syscall(SYS_pidfd_send_signal, c->handle, SIGKILL, NULL, 0);
        reap(c->pid);
        release_slot(t, i);
    }
    if (f->inbox) {
        // Never return into the parent's launcher, run host destructors or
        // flush a second copy of a profile from a fork child.
        atomic_store(&f->inbox->fatal, t->fatal_signal);
        atomic_store(&f->inbox->exited, bx_clock_ns(CLOCK_MONOTONIC));
        fflush(stdout);
        fflush(stderr);
        _exit(code);
    }
    if (f->limit > 1 && !f->subreaper) prctl(PR_SET_CHILD_SUBREAPER, 0);
    munmap(f->shared, f->limit * sizeof *f->shared);
    free(f);
    t->family = NULL;
}

void bx_child_signals(struct bx_process *p) {
    struct mailbox *inbox = p->task->family->inbox;
    if (p->slot || !inbox || !atomic_load(&inbox->pending)) return;
    unsigned pending = atomic_exchange(&inbox->pending, 0);
    while (pending) {
        bx_signal_queue(p, __builtin_ctz(pending) + 1);
        pending &= pending - 1;
    }
}

int bx_child_kill(struct bx_process *p, int pid, unsigned sig) {
    struct bx_family *f = p->task->family;
    if (sig >= 32) return 22;
    if (!f || pid < 1) return 3;
    for (unsigned i = 0; i < f->limit; ++i) {
        struct child *c = f->slots + i;
        if (c->pid != pid) continue;
        if (sig == 9) return syscall(SYS_pidfd_send_signal, c->handle, SIGKILL, NULL, 0) ? 3 : 0;
        if (sig) atomic_fetch_or(&f->shared[i].pending, UINT32_C(1) << (sig - 1));
        return 0;
    }
    return 3;
}

// The main thread holds the task gate throughout fork. Other guest threads
// are between dispatches or asleep, and no background JIT worker can exist.
// The child needs fresh host synchronization objects with no inherited waiters.
int bx_fork(struct bx_process *p, uint64_t *out) {
    struct bx_task *t = p->task;
    struct bx_family *f = t->family;
    if (!f) return 78;
    if (f->depth >= 2 || p->slot || p->callbacks || t->stopping) return 45;
    struct bx_task *next = malloc(sizeof *next);
    if (!next) return 12;
    // Allocate a new task before fork so the child never uses an inherited
    // condvar. Exclude the old pthread objects from the copy.
    size_t off = offsetof(struct bx_task, thread);
    memcpy((char *)next + off, (char *)t + off, sizeof *next - off);
    if (pthread_mutex_init(&next->gate, NULL)) { free(next); return 12; }
    if (pthread_cond_init(&next->change, NULL)) {
        pthread_mutex_destroy(&next->gate);
        free(next);
        return 12;
    }
    int sync[2], err = 35;
    pid_t parent = getpid();
    unsigned i;
    for (i = 0; i < f->limit; ++i) {
        pid_t empty = 0;
        if (atomic_compare_exchange_strong(&f->shared[i].owner, &empty, parent)) break;
    }
    if (i == f->limit || pipe2(sync, O_CLOEXEC)) goto done;
    atomic_store(&f->shared[i].pending, 0);
    atomic_store(&f->shared[i].fatal, 0);
    atomic_store(&f->shared[i].exited, 0);
    next->started = bx_clock_ns(CLOCK_MONOTONIC);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (!pid) {
        atomic_store(&f->shared[i].pid, getpid());
        close(sync[1]);
        char ok;
        int ready = read(sync[0], &ok, 1);
        close(sync[0]);
        if (ready != 1 || prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(126);
        f->inbox = &f->shared[i];
        for (unsigned k = 0; k < f->limit; ++k)
            if (f->slots[k].pid) close(f->slots[k].handle);
        ++f->depth;
        memset(f->slots, 0, sizeof f->slots);
        p->task = next;
        p->host = pthread_self();
        p->pending = 0;
        p->local.width = 0;
        next->timer_due = next->timer_interval = 0;
        // The child has its own Mach namespace. Inherited numeric names
        // must never grant access to a parent receive right or dispatch job.
        bx_ipc_close(next);
        next->member = i + 1;
        next->bootstrap = p->reply_port = 0;
        memset(p->ram + p->tls + 16, 0, 4);
        bx_dispatch_end(next);
        next->workers = 0;
        next->active = p;
        next->waiters = NULL;
        memset(&next->thread[1], 0, (BX_THREADS - 1) * sizeof *next->thread);
        pthread_mutex_lock(&next->gate);
        *out = 0;
        return 0;
    }
    if (pid > 0) {
        struct child *c = f->slots + i;
        atomic_store(&f->shared[i].pid, pid);
        c->pid = pid;
        c->started = next->started;
        c->handle = syscall(SYS_pidfd_open, pid, 0);
        // Retain our read end until after writing, so no SIGPIPE can reach
        // the host even if the child terminated before the handshake.
        if (c->handle >= 0 && bx_bus_join(t, i + 1, pid) && write(sync[1], "!", 1) == 1) {
            *out = pid;
            err = 0;
        }
    }
    close(sync[0]);
    close(sync[1]);
    if (pid > 0 && err) reap(pid);
done:
    if (err && i < f->limit) release_slot(t, i);
    pthread_cond_destroy(&next->change);
    pthread_mutex_destroy(&next->gate);
    free(next);
    return err;
}

// Observe an owned child without consuming its wait status. Linux's
// five-argument waitid also reports resource use on the WNOWAIT path.
static int observe(struct bx_task *t, uint64_t pid, int *status, struct rusage *usage,
                   uint64_t *started, uint64_t *exited) {
    struct bx_family *f = t->family;
    if (!f || !pid || pid > INT32_MAX) return -1;
    for (unsigned i = 0; i < f->limit; ++i) {
        struct child *c = f->slots + i;
        if (c->pid != (pid_t)pid) continue;
        siginfo_t si = {0};
        int rc;
        do rc = syscall(SYS_waitid, P_PIDFD, c->handle, &si, WNOHANG | WNOWAIT | WEXITED, usage);
        while (rc < 0 && errno == EINTR);
        if (rc < 0) return -1;
        if (!si.si_pid) return 0;
        uint32_t fatal = atomic_load(&f->shared[i].fatal);
        if (status) *status = si.si_code != CLD_EXITED ? si.si_status :
                              fatal ? (int)fatal : si.si_status << 8;
        if (started) *started = c->started;
        if (exited) {
            *exited = atomic_load(&f->shared[i].exited);
            if (!*exited) *exited = bx_clock_ns(CLOCK_MONOTONIC);
        }
        return 1;
    }
    return -1;
}

int bx_child_status(struct bx_task *t, uint64_t pid, int *status) {
    return observe(t, pid, status, NULL, NULL, NULL);
}

// Death notifications are observable before waitpid consumes the status.
void bx_family_scan(struct bx_task *t) {
    struct bx_family *f = t->family;
    if (!f) return;
    for (unsigned i = 0; i < f->limit; ++i) {
        struct child *c = f->slots + i;
        if (!c->pid || c->retired || bx_child_status(t, c->pid, NULL) != 1) continue;
        bx_bus_leave(t, i + 1, c->pid, false);
        c->retired = true;
    }
}

static int pid_usage(struct bx_process *p, uint64_t *x) {
    int version = x[1];
    uint64_t info[37] = {0}; // rusage_info_v4 (296 bytes), v0 prefix is 96
    size_t size = version == 0 ? 96 : sizeof info;
    if (version != 0 && version != 4) return 22;
    uint64_t dest = bx_strip(x[2]);
    if (!bx_access(p, dest, size, BX_W)) return 14;
    struct rusage r = {0};
    if ((uint32_t)x[0] == bx_pid(p)) {
        if (getrusage(RUSAGE_SELF, &r)) return 5;
        info[10] = p->task->started;
    } else {
        int rc = observe(p->task, (uint32_t)x[0], NULL, &r, info + 10, info + 11);
        if (rc <= 0) return rc ? 3 : 45;
    }
    info[2] = (uint64_t)r.ru_utime.tv_sec * BX_NS + r.ru_utime.tv_usec * 1000;
    info[3] = (uint64_t)r.ru_stime.tv_sec * BX_NS + r.ru_stime.tv_usec * 1000;
    info[6] = r.ru_majflt;
    memcpy(p->ram + dest, info, size);
    return 0;
}

enum { DARWIN_RUSAGE_SIZE = 18 * 8 };

static void store_usage(struct bx_process *p, uint64_t dest, const struct rusage *r) {
    // LP64 Darwin timeval pairs have 32-bit microseconds, then four bytes of padding.
    int64_t data[18] = {r->ru_utime.tv_sec, (uint32_t)r->ru_utime.tv_usec,
        r->ru_stime.tv_sec, (uint32_t)r->ru_stime.tv_usec, r->ru_maxrss * 1024,
        r->ru_ixrss, r->ru_idrss, r->ru_isrss, r->ru_minflt, r->ru_majflt, r->ru_nswap,
        r->ru_inblock, r->ru_oublock, r->ru_msgsnd, r->ru_msgrcv, r->ru_nsignals,
        r->ru_nvcsw, r->ru_nivcsw};
    memcpy(p->ram + dest, data, sizeof data);
}

static int wait_for(struct bx_process *p, int pid, uint64_t addr, unsigned opts,
                    uint64_t usage, uint64_t *out) {
    struct bx_family *f = p->task->family;
    if (opts & ~1u) return 22;
    if (!f || !pid || pid < -1) return 10;
    for (;;) {
        if (addr && !bx_access(p, addr, 4, BX_W)) return 14;
        if (usage && !bx_access(p, usage, DARWIN_RUSAGE_SIZE, BX_W)) return 14;
        bool found = false;
        for (unsigned i = 0; i < f->limit; ++i) {
            struct child *c = f->slots + i;
            if (!c->pid || (pid != -1 && pid != c->pid)) continue;
            found = true;
            int status;
            struct rusage result;
            int rc = wait4(c->pid, &status, WNOHANG, usage ? &result : NULL);
            if (!rc) continue;
            if (rc < 0 && errno != ECHILD) return 4;
            unsigned fatal = atomic_load(&f->shared[i].fatal);
            release_slot(p->task, i);
            if (rc < 0) return 10;
            // A guest signal need not have the same number on Linux.
            int darwin = WIFSIGNALED(status) ? WTERMSIG(status) :
                         fatal ? (int)fatal : WEXITSTATUS(status) << 8;
            bx_child_reaped(p->task, rc, darwin);
            if (addr) memcpy(p->ram + addr, &darwin, 4);
            if (usage) store_usage(p, usage, &result);
            *out = rc;
            return 0;
        }
        if (!found) return 10;
        if (opts & 1) { *out = 0; return 0; }
        if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
        bx_wait(p, NULL);
    }
}

int bx_process_trap(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    if (nr == 2) return bx_fork(p, out);
    if (nr == 7) return wait_for(p, x[0], bx_strip(x[1]), x[2], bx_strip(x[3]), out);
    if (nr == 117) {
        int who = x[0];
        if (who != 0 && who != -1) return 22;
        uint64_t dest = bx_strip(x[1]);
        if (!bx_access(p, dest, DARWIN_RUSAGE_SIZE, BX_W)) return 14;
        struct rusage result;
        if (getrusage(who == 0 ? RUSAGE_SELF : RUSAGE_CHILDREN, &result)) return 5;
        store_usage(p, dest, &result);
        return 0;
    }
    if (nr == 37) {
        if ((uint32_t)x[0] != bx_pid(p)) return bx_child_kill(p, x[0], x[1]);
        if ((uint32_t)x[1] >= 32) return 22;
        bx_signal_queue(p, (uint32_t)x[1]);
        return 0;
    }
    return 78;
}

int bx_process_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    int rc = nr == BX_fork ? bx_fork(p, out) :
             nr == BX_proc_pid_rusage ? pid_usage(p, x) :
             nr == BX_getrusage ? bx_process_trap(p, 117, x, out) :
             nr == BX_wait ? wait_for(p, -1, bx_strip(x[0]), 0, 0, out) :
             wait_for(p, x[0], bx_strip(x[1]), x[2], nr == BX_wait4 ? bx_strip(x[3]) : 0, out);
    if (rc == 4 && bx_restart(p, false, out)) return -1;
    return rc ? bx_errno(p, out, rc) : -1;
}
