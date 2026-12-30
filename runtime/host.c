#define _GNU_SOURCE
#include "loader.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

int bx_open_image(struct bx_process *p, const char *path) {
    int (*darwin_open)(const char *, int, ...) = bx_symbol(p, "open");
    // A Darling namespace miss must never fall through to the ELF host.
    if (p->api) return darwin_open ? darwin_open(path, 4 | 0x1000000) : -1;
    if (!strncmp(path, "/Volumes/SystemRoot/", 20)) path += 19;
    return open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
}

int bx_execute(struct bx_process *p) {
    struct bx_profile *profile = p->task->profile;
    a64_core_GuestState *cpu = &p->cpu;
    for (;;) {
        if (bx_schedule(p)) return p->task->status;
        int signal_status = bx_signals(p);
        if (signal_status >= 0) return signal_status;
        bool sample = profile->samples && !profile->failed &&
            (profile->shards || !p->gateway || cpu->pc < p->gateway);
        unsigned blocks = sample ? 1 : 128;
        if (p->task->debugger) {
            int code = bx_debug_before(p, &blocks);
            if (code >= 0) return code;
        }
        if (sample && (profile->used < BX_MAX_SAMPLES || bx_profile_merge(profile)))
            profile->samples[profile->used++] = cpu->pc;
        uint64_t start = 0;
        if (p->task->sampler) {
            if (blocks > 32) blocks = 32;
            start = bx_sampler_begin(p);
        }
        uint64_t ran = bx_dispatch(p, blocks);
        if (start) bx_sampler_end(p, start);
        if (cpu->exit_reason == BX_HALT) return cpu->x[0] & 255;
        if (cpu->exit_reason == BX_SVC) {
            int code = bx_svc(p);
            if (code == BX_REPLACE) code = bx_init_group(p, 0);
            if (code == BX_UNWIND && p->callbacks == p->unwind) continue;
            if (code != -1) return code;
            continue;
        }
        if (ran && cpu->exit_reason == BX_NONE) continue;
        if (p->task->debugger) {
            int code = bx_debug_exception(p);
            if (code >= 0) return code;
            continue;
        }
        if (bx_exception(p)) continue;
        if (p->origin && bx_env(p->origin->env, "BLOODX86SIM_BACKTRACE")) bx_guest_dump(p);
        if (cpu->exit_reason == BX_FAULT && cpu->exit_imm < p->stack &&
            p->stack - cpu->exit_imm <= BX_DARWIN_PAGE)
            fputs("blood arm64host: guest stack overflow\n", stderr);
        fprintf(stderr, "blood arm64host: pc=0x%" PRIx64 " reason=%" PRIu64
                " detail=0x%" PRIx64 "\n", cpu->pc, cpu->exit_reason, cpu->exit_imm);
        // The CLI retains its generic memory-fault status (139), while
        // waitpid inside the guest sees Darwin's SIGBUS versus SIGSEGV.
        p->task->fatal_signal = cpu->exit_reason == BX_FAULT ? bx_memory_signal(p, cpu->exit_imm) :
                                cpu->exit_reason == BX_BRK ? 5 :
                                cpu->exit_reason == BX_UNIMPL ? 4 : 0;
        if (cpu->exit_reason == BX_FAULT) return 139;
        if (cpu->exit_reason == BX_BRK) return 133;
        if (cpu->exit_reason == BX_UNIMPL) return 132;
        return 126;
    }
}

static int run(struct bx_process *p, char **envp, const struct stat *st, const uint8_t *raw,
               uint64_t text, int (*ready)(void *), void *context) {
    p->engine = bloodx86_engine_create(16 << 20, 14, 0);
    if (!p->engine) return 126;
    if (!bx_env(envp, "BLOODX86SIM_NO_FMA") && __builtin_cpu_supports("avx") &&
        __builtin_cpu_supports("fma"))
        bloodx86_engine_enable_fma(p->engine, 1);
    const char *cache = bx_env(envp, "BLOODX86SIM_AOT");
    const char *output = bx_env(envp, "BLOODX86SIM_PROFILE");
    uint64_t key = 0;
    if (output || cache) {
        key = bloodx86_macho_key(raw, st->st_size, text);
        if (!key) return 126;
    }
    if (cache && !bloodx86_engine_load_aot(p->engine, (const uint8_t *)cache, strlen(cache), key)) {
        fputs("blood arm64host: cannot load matching AOT image\n", stderr);
        return 126;
    }
    const char *shards = bx_env(envp, "BLOODX86SIM_SHARDS");
    const char *trace = bx_env(envp, "BLOODX86SIM_SHARD_PROFILE");
    uint64_t shard_key = 0;
    if ((trace && (!shards || output)) ||
        (shards && bx_catalog(p, shards, &shard_key, trace ? trace : output))) {
        fputs("blood arm64host: invalid shard catalog or profile settings\n", stderr);
        return 126;
    }
    struct bx_profile prof = {.shards = trace != NULL};
    if (trace) {
        output = trace;
        key = shard_key;
    }
    if (bx_image_path_conflict(p, output) || bx_profile_open(&prof, output, key, st, cache)) {
        fputs("blood arm64host: invalid profile output\n", stderr);
        return 126;
    }
    int code = 126;
    if (bx_task_begin(p, &prof) == 0) {
        const char *debugger = bx_env(envp, "BLOODX86SIM_GDB");
        if (bx_bundle_begin(p, envp, output) || bx_container_begin(p, envp)) {
            fputs("blood arm64host: invalid, unsafe or oversized app resources or profile conflict\n", stderr);
            bx_profile_discard(&prof);
            return bx_task_end(p, 126);
        }
        code = (bx_frame_begin(p, envp) ||
                bx_sampler_open(p, envp) || bx_jit_init(p, envp) ||
                bx_family_begin(p, envp))
               ? 126 : bx_init_group(p, 0);
        if (code < 0 && ready) code = bx_ready(p, ready, context);
        if (code < 0 && debugger) code = bx_debug(p, debugger);
        if (code < 0) code = bx_execute(p);
        code = bx_finish(p, code);
        code = bx_task_end(p, code);
    }
    if (bx_env(envp, "BLOODX86SIM_STATS")) bx_stats(p);
    // Constructors or the main program may have opened additional images.
    if (bx_image_path_conflict(p, output)) {
        bx_profile_discard(&prof);
        fputs("blood arm64host: profile would overwrite a loaded image\n", stderr);
        return 126;
    }
    if (bx_profile_close(&prof)) { perror("blood arm64host profile"); return 126; }
    return code;
}

// The dynamic iOS bootstrap is opt-in. Only the initial unresolved image
// can transfer control, never an image after the first guest instruction.
static int compat(const char *library, int argc, char **argv, char **envp, char **apple,
                  const struct bx_darwin_api *api) {
    if (!api || !library || *library != '/') {
        fputs("blood arm64host: image needs dyld and a compatible Simulator Runtime\n", stderr);
        return 126;
    }
    void *handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        fprintf(stderr, "blood arm64host: %s\n", dlerror());
        return 127;
    }
    __typeof__(&a64_host_main) entry = dlsym(handle, "a64_host_main");
    if (!entry || entry == a64_host_main) {
        fputs("blood arm64host: invalid compatibility library\n", stderr);
        dlclose(handle);
        return 127;
    }
    // An upstream runtime may keep callbacks and guest threads after main.
    fprintf(stderr, "blood arm64host: dyld via %s\n", library);
    return entry(argc, argv, envp, apple, api);
}

int a64_host_main(int argc, char **argv, char **envp, char **apple,
                  const struct bx_darwin_api *api) {
    return bloodx86_arm64host_run(argc, argv, envp, apple, api, NULL, NULL);
}

int bloodx86_arm64host_run(int argc, char **argv, char **envp, char **apple,
                         const struct bx_darwin_api *api, int (*ready)(void *), void *context) {
    if (argc < 1 || !argv || (api && api->version != 1)) return 127;
    const char *path = bx_env(envp, "X86SIM_A64_EXE");
    int first = path ? 0 : 1;
    if (argc <= first) return 2;
    if (!path) path = argv[1];
    if (!path || !*path) return 2;
    struct bx_process p = {.api = api};
    struct stat st;
    int fd = bx_open_image(&p, path);
    // In nonroot mode mldr can pass the Linux spelling of an executable
    // outside the prefix. Resolve it through Darling's SystemRoot mount
    // only on an actual namespace miss, never for a denied or manual open.
    char mounted[PATH_MAX];
    int *darwin_error = fd < 0 && api && !first && api->error ? api->error() : NULL;
    if (darwin_error && *darwin_error == ENOENT &&
        path[0] == '/' && strncmp(path, "/Volumes/SystemRoot/", 20)) {
        int n = snprintf(mounted, sizeof mounted, "/Volumes/SystemRoot%s", path);
        if (n > 0 && (size_t)n < sizeof mounted) {
            path = mounted;
            fd = bx_open_image(&p, path);
        }
    }
    uint8_t *raw = bx_read_image(fd, &st);
    if (fd >= 0) close(fd);
    if (!raw) {
        fprintf(stderr, "blood arm64host: cannot read %s\n", path);
        return 127;
    }
    int result = 126;
    x64_jit_MachOInfo info = {0};
    if (blood_thread_enter() != 0) goto unmap;
    if (bloodx86_macho_info(raw, st.st_size, &info) != 1) {
        fputs("blood arm64host: invalid ARM64 executable\n", stderr);
    } else if (info.dependencies && api && bx_env(envp, "BLOODX86SIM_COMPAT_JIT")) {
        if (ready) {
            fputs("blood arm64host: host callback requires native execution\n", stderr);
            blood_thread_leave();
            goto unmap;
        }
        blood_thread_leave();
        free(raw);
        return compat(bx_env(envp, "BLOODX86SIM_COMPAT_JIT"), argc, argv, envp, apple, api);
    } else {
        const struct bx_origin origin = {raw, &st, &info, envp, path};
        p.origin = &origin;
        int mapped = bx_map_image(&p, raw, &st, &info, path, envp);
        if (mapped == -2) {
            fputs("blood arm64host: image needs dyld and a compatible Simulator Runtime\n", stderr);
        } else if (mapped || bx_stack(&p, argc - first, argv + first, envp, path, true)) {
            fputs("blood arm64host: invalid address space or argument vector\n", stderr);
        } else {
            result = run(&p, envp, &st, raw, info.text, ready, context);
        }
    }
    if (p.engine) bloodx86_engine_destroy(p.engine);
    bx_unmap(&p);
    blood_thread_leave();
unmap:
    free(raw);
    return result;
}
