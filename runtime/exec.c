// Restart a previously verified ARM64 image inside the interpreter. No
// guest argument, environment variable or file name is passed to host exec.
#define _GNU_SOURCE
#include "loader.h"
#include "spawn.h"
#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_VECTOR = 65536, MAX_STRINGS = 2 << 20 };

static int variable(struct bx_process *p, bool unset) {
    const uint64_t *x = p->cpu.x;
    const char *key = bx_string(p, x[0], SIZE_MAX);
    const char *value = unset ? "" : bx_string(p, x[1], SIZE_MAX);
    if (!key || !value) return 14;
    if (!*key || strchr(key, '=')) return 22;
    size_t length = strlen(key), bytes = length + strlen(value) + 2;
    struct bx_task *t = p->task;
    unsigned n = 0, at = MAX_VECTOR;
    for (; n < MAX_VECTOR; ++n) {
        uint64_t entry, pos = t->envp + n * 8;
        if (!bx_access(p, pos, 8, BX_R)) return 14;
        memcpy(&entry, p->ram + pos, 8);
        if (!entry) break;
        const char *v = bx_string(p, entry, SIZE_MAX);
        if (!v) return 14;
        if (at == MAX_VECTOR && !strncmp(v, key, length) && v[length] == '=') at = n;
    }
    if (n == MAX_VECTOR) return 7;
    if (unset ? at == MAX_VECTOR : at < n && !x[2]) return 0;
    if (!unset && (bytes > MAX_STRINGS - t->env_bytes || (at == MAX_VECTOR && n + 1 == MAX_VECTOR)))
        return 12;
    // Publish a new guest vector only after checking the previous one.
    // Keep strings valid for pointers returned by earlier getenv calls.
    if (!t->dynamic_env) {
        uint64_t table = bx_alloc(p, MAX_VECTOR * 8, 16);
        if (!table) return 12;
        memmove(p->ram + table, p->ram + t->envp, (n + 1) * 8);
        t->dynamic_env = true;
        t->envp = table;
        memcpy(p->ram + p->gateway + BX_DARWIN_PAGE + 112, &table, 8);
    }
    if (!bx_access(p, t->envp, (n + 1 + (at == MAX_VECTOR)) * 8, BX_W)) return 14;
    if (unset) {
        uint8_t *slot = p->ram + t->envp + at * 8;
        memmove(slot, slot + 8, (n - at) * 8);
    } else {
        uint64_t item = bx_alloc(p, bytes, 16);
        if (!item) return 12;
        memmove(p->ram + item, key, length);
        p->ram[item + length] = '=';
        memmove(p->ram + item + length + 1, value, bytes - length - 1);
        if (at == MAX_VECTOR) {
            at = n;
            memset(p->ram + t->envp + (n + 1) * 8, 0, 8);
        }
        memcpy(p->ram + t->envp + at * 8, &item, 8);
        t->env_bytes += bytes;
    }
    return 0;
}

// Hold the task gate until the replacement stack has copied every string.
// This is a guest-to-guest copy, including literal environment keys.
static int vector(struct bx_process *p, uint64_t base, char ***out, unsigned *count, size_t *bytes) {
    base = bx_strip(base);
    unsigned capacity = 0;
    for (unsigned i = 0; i < MAX_VECTOR; ++i) {
        if (i == capacity) {
            capacity = capacity ? capacity * 2 : 16;
            void *v = realloc(*out, capacity * sizeof **out);
            if (!v) return 12;
            *out = v;
        }
        uint64_t item = 0;
        if (base) {
            if (!bx_access(p, base + 8 * i, 8, BX_R)) return 14;
            memcpy(&item, p->ram + base + 8 * i, 8);
        }
        if (!item) {
            (*out)[i] = NULL;
            *count = i;
            return 0;
        }
        const char *arg = bx_string(p, item, SIZE_MAX);
        if (!arg) return 14;
        *bytes += strlen(arg) + 1;
        if (*bytes > MAX_STRINGS) return 7;
        (*out)[i] = (char *)arg;
    }
    return 7;
}

static int replace_image(struct bx_process *p, const char *path, unsigned argc, char **argv, char **env,
                         const struct bx_spawn *spec) {
    const struct bx_origin *o = p->origin;
    struct bx_fd_plan plan = {0};
    int error = bx_storage_plan(p, spec, &plan);
    if (error) { bx_storage_discard(p->task, &plan); return error; }
    struct bx_process next = {.origin = o, .engine = p->engine, .sigmask = p->sigmask};
    if (spec->attr.flags & BX_SPAWN_MASK)
        next.sigmask = spec->attr.mask & ~((1u << 8) | (1u << 16));
    // A guest copy supplies only a visible name. Never make it a library
    // search root, use it for host file access, or interpret its environment
    // as loader settings. xpcproxy_sim defers optional library preloads until
    // it transitions to the final program.
    const char *canonical = p->loader->images[0].path;
    bool renamed = strcmp(path, canonical) != 0;
    const char *leaf = strrchr(path, '/');
    next.launch_proxy = renamed && leaf && !strcmp(leaf + 1, "xpcproxy_sim");
    if (bx_map_image(&next, o->raw, o->identity, o->info, canonical, o->env) ||
        (renamed && !(next.loader->images[0].guest_path = bx_loader_string(&next, path))) ||
        bx_stack(&next, argc, argv, env, path, false) ||
        bloodx86_engine_invalidate(p->engine) != 1 ||
        bx_task_begin(&next, p->task->profile)) {
        bx_storage_discard(p->task, &plan);
        bx_unmap(&next);
        return 12;
    }
    error = bx_storage_prepare(&plan);
    if (error) {
        bx_storage_discard(p->task, &plan);
        bx_task_end(&next, 126);
        bx_unmap(&next);
        return error;
    }
    next.task->started = p->task->started;
    // Inherit the launcher's idle policy and counters but no addresses
    // or deadline from the executable that is being retired.
    next.task->idle = (struct bx_idle){
        .interval = p->task->idle.interval, .trims = p->task->idle.trims,
        .measured = p->task->idle.measured, .reclaimed = p->task->idle.reclaimed
    };
    next.task->family = p->task->family;
    p->task->family = NULL;
    if (p->task->bus) {
        bx_bus_leave(p->task, p->task->member, bx_pid(p), true);
        next.task->bus = p->task->bus;
        next.task->member = p->task->member;
        p->task->bus = NULL;
    }
    uint32_t defaults = spec->attr.flags & BX_SPAWN_DEF ? spec->attr.defaults : 0;
    for (unsigned i = 1; i < 32; ++i)
        if (p->task->action[i].handler == 1 && !(defaults & (1u << (i - 1))))
            next.task->action[i].handler = 1;
    bx_storage_exec(p->task, next.task, &plan);
    bx_task_end(p, 0);
    next.cpu.insn_count += p->cpu.insn_count;
    bx_unmap(p);
    *p = next;
    p->task->thread[0] = p;
    return BX_REPLACE;
}

static int request(struct bx_process *p, uint64_t name, uint64_t args, uint64_t vars,
                   bool spawn, uint64_t pid_dest, const struct bx_spawn *spec) {
    const char *path = bx_string(p, name, 4096);
    if (!path) return 14;
    // A relative argv[0] can be the exact path originally supplied by
    // the launcher. Accept that spelling without probing the host again.
    bool self = !strcmp(path, p->loader->images[0].path) ||
                (p->origin && !strcmp(path, p->origin->path));
    struct bx_task *t = p->task;
    if (!self && (!spawn || !t->family)) {
        int error = bx_verify_copy(p, path);
        if (error) return error;
    }
    if (!p->origin || p->api || p->slot || p->callbacks || t->debugger || t->sampler ||
        t->jit || t->profile->samples || bx_env(p->origin->env, "BLOODX86SIM_FRAME_RING") ||
        (!spawn && t->workers)) return 45;
    if (pid_dest && !bx_access(p, pid_dest, 4, BX_W)) return 14;
    size_t bytes = 0;
    char **argv = NULL, **env = NULL;
    unsigned argc, envc;
    int rc = vector(p, args, &argv, &argc, &bytes);
    if (!rc && !argc) rc = 22;
    if (!rc) rc = vector(p, vars, &env, &envc, &bytes);
    // POSIX requires the parent to report activation errors and not leak
    // an unreported zombie. Use a private close-on-exec status channel.
    uint64_t pid = 0;
    int status[2] = {-1, -1};
    if (!rc && spawn) {
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, status)) rc = 24;
        else rc = bx_fork(p, &pid);
    }
    if (!rc && pid) {
        close(status[1]);
        int result;
        ssize_t n;
        do n = recv(status[0], &result, sizeof result, 0); while (n < 0 && errno == EINTR);
        close(status[0]);
        rc = n == sizeof result ? result : 5;
        if (rc) bx_spawn_failed(p, pid);
        else if (pid_dest) {
            uint32_t child = pid;
            memcpy(p->ram + pid_dest, &child, 4);
        }
    } else if (!rc) {
        // Resolve the target in the child after copying argv/env and
        // reserving its process slot. An unavailable image goes through
        // the same activation handshake and reap as any other exec error.
        // Only the immutable image supplied by the launcher can execute.
        if (!self && spawn) rc = bx_verify_copy(p, path);
        if (!rc) rc = replace_image(p, self ? p->loader->images[0].path : path, argc, argv, env, spec);
        if (spawn) {
            close(status[0]);
            int result = rc == BX_REPLACE ? 0 : rc;
            ssize_t n;
            do n = send(status[1], &result, sizeof result, MSG_NOSIGNAL);
            while (n < 0 && errno == EINTR);
            close(status[1]);
            if (result || n != sizeof result) _exit(126);
        }
    } else if (status[0] >= 0) {
        close(status[0]);
        close(status[1]);
    }
    free(argv);
    free(env);
    return rc;
}

int bx_relaunch(struct bx_process *p, uint64_t path, uint64_t args, uint64_t vars) {
    static const struct bx_spawn plain;
    return request(p, path, args, vars, false, 0, &plain);
}

int bx_exec_call(struct bx_process *p, enum call nr, uint64_t *out) {
    const uint64_t *x = p->cpu.x;
    int rc;
    if (nr == BX_posix_spawn) {
        struct bx_spawn spec = {0};
        rc = bx_spawn_read(p, &spec);
        bool spawn = !(spec.attr.flags & BX_SPAWN_EXEC);
        if (!rc) rc = request(p, x[1], x[4], x[5], spawn, spawn ? bx_strip(x[0]) : 0, &spec);
        free(spec.paths);
        if (rc == BX_REPLACE) return rc;
        *out = rc;
        return -1;
    }
    if (nr >= BX_posix_spawnattr_init) {
        *out = bx_spawn_option(p, nr);
        return -1;
    }
    if (nr == BX_execv || nr == BX_execve) {
        rc = bx_relaunch(p, x[0], x[1], nr == BX_execv ? p->task->envp : x[2]);
        if (rc == BX_REPLACE) return rc;
    } else rc = variable(p, nr == BX_unsetenv);
    return rc ? bx_errno(p, out, rc) : -1;
}
