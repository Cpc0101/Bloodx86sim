// Standalone ELF client of the same entry point that Darling looks up.
// Provide a checked standalone loader. mldr calls the library directly
// with its own image and arguments and never goes through this CLI.
#define _GNU_SOURCE
#include "arm64host.h"
#include "darling_exec.h"
#include "sfbr.h"
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

static const struct bx_option options[] = {
    {"--trim-idle-ms", "BLOODX86SIM_TRIM_IDLE_MS", NULL},
    {"--gdb", "BLOODX86SIM_GDB", NULL},
    {"--profiler", "BLOODX86SIM_PROFILER", NULL},
    {"--sample-us", "BLOODX86SIM_SAMPLE_US", NULL},
    {"--profile", "BLOODX86SIM_PROFILE", NULL},
    {"--aot", "BLOODX86SIM_AOT", NULL},
    {"--shard-profile", "BLOODX86SIM_SHARD_PROFILE", NULL},
    {"--shards", "BLOODX86SIM_SHARDS", NULL},
    {"--dyld-cache", "BLOODX86SIM_DYLD_CACHE", NULL},
    {"--runtime-root", "BLOODX86SIM_RUNTIME_ROOT", NULL},
    {"--library-path", "BLOODX86SIM_LIBRARY_PATH", NULL},
    {"--children", "BLOODX86SIM_CHILDREN", NULL},
    {"--frame-ring", "BLOODX86SIM_FRAME_RING", NULL},
    {"--app-container", "BLOODX86SIM_CONTAINER", NULL},
    {"--load-dylib", "BLOODX86SIM_LOAD_DYLIB", NULL},
    {"--compilers", "BLOODX86SIM_COMPILERS", NULL},
    {"--parallel", "BLOODX86SIM_PARALLEL", NULL},
    {"--objc-cache", "BLOODX86SIM_OBJC_CACHE", NULL},
    {"--no-fma", "BLOODX86SIM_NO_FMA", "1"},
    {"--dyld-trace", "BLOODX86SIM_DYLD_TRACE", "1"},
    {"--stats", "BLOODX86SIM_STATS", "1"},
    {"--backtrace", "BLOODX86SIM_BACKTRACE", "1"},
    {NULL, NULL, NULL}
};

static int usage(int code) {
    fputs("usage: arm64host [OPTIONS] [--] FILE [ARG ...]\n"
          "       arm64host [OPTIONS] --app BUNDLE.app [ARG ...]\n"
          "       arm64host --check-darling [--json]\n"
          "  --data-dir DIR                persist documents and preferences for --app\n"
          "  --darling PREFIX              use staged Darling (set DPREFIX separately)\n"
          "  --dyld-trace                  trace linked images on stderr\n"
          "  --trim-idle-ms N              reclaim private code during idle waits (1..86400000)\n"
          "  --gdb UNIX_SOCKET             wait for a local GDB connection\n"
          "  --profiler NEW.json           export guest CPU stacks for Speedscope\n"
          "  --sample-us N                 sampling interval (10..1000000, default 1000)\n"
          "  --aot FILE.baot               load trusted executable translations\n"
          "  --profile TRACE.live          collect single-image AOT feedback\n"
          "  --dyld-cache CACHE            map a Simulator shared cache\n"
          "  --runtime-root RuntimeRoot    use its shared cache and guest library paths\n"
          "  --library-path DIRECTORY      search for guest libraries\n"
          "  --children N                  allow up to N guest descendants (1..32)\n"
          "  --frame-ring /NAME            publish a new guest SFBR ring in /dev/shm\n"
          "  --load-dylib A[:B...]         initialize guest dylibs before the main image\n"
          "  --shards DIRECTORY            load a trusted AOT catalog on demand\n"
          "  --shard-profile TRACE.live    collect feedback for the catalog\n"
          "  --compilers N                 background compiler threads (0..8)\n"
          "  --parallel 0|1                batch ready guest threads\n"
          "  --objc-cache high16           enable the Simulator libobjc cache layout\n"
          "  --no-fma                      disable native FMA for this run\n"
          "  --backtrace                   print guest threads on an unhandled fault\n"
          "  --stats                       write dispatch metrics to stderr\n",
          code ? stderr : stdout);
    return code;
}

// A container can report a recent kernel yet return ENOSYS for both
// operations used by darlingserver at startup. Probe our own memory only.
static int check_darling(int json, int quiet) {
    char a = 'A', b = 'B';
    struct iovec local = {&a, 1}, remote = {&b, 1};
    ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    int read_error = n < 0 ? errno : n != 1 || a != 'B' ? EIO : 0;
    a = 'C';
    n = process_vm_writev(getpid(), &local, 1, &remote, 1, 0);
    int write_error = n < 0 ? errno : n != 1 || b != 'C' ? EIO : 0;
    int failed = read_error || write_error;
    if (quiet) {
        if (failed) fputs("arm64host: process_vm access unavailable, run check --darling for details\n", stderr);
    } else if (json) {
        printf("{\"supported\":%s,\"process_vm_readv_errno\":%d,\"process_vm_writev_errno\":%d}\n",
               failed ? "false" : "true", read_error, write_error);
    } else {
        printf("Darling process_vm_readv: %s\n", read_error ? strerror(read_error) : "ok");
        printf("Darling process_vm_writev: %s\n", write_error ? strerror(write_error) : "ok");
    }
    return failed;
}

// Keep plist decoding outside the launcher and the hot runtime. Replace
// the helper process with arm64host again once the bundle has been checked.
static int bundle(int argc, char **argv, int index, int data) {
    char script[PATH_MAX], position[48];
    ssize_t len = readlink("/proc/self/exe", script, sizeof script - 1);
    if (len <= 0 || len >= (ssize_t)sizeof script - 1) return 126;
    script[len] = 0;
    char *base = strrchr(script, '/');
    if (!base || base - script + sizeof "/guest_app.py" > sizeof script) return 126;
    strcpy(base, "/guest_app.py");
    snprintf(position, sizeof position, "%d:%d", index - 1, data);
    char **cmd = calloc((size_t)argc + 4, sizeof *cmd);
    if (!cmd) return 126;
    cmd[0] = "python3";
    cmd[1] = "-I";
    cmd[2] = script;
    cmd[3] = position;
    memcpy(cmd + 4, argv + 1, argc * sizeof *argv);
    execvp(cmd[0], cmd);
    perror("arm64host: python3");
    free(cmd);
    return 126;
}

int main(int argc, char **argv) {
    if (!getenv("X86SIM_A64_EXE")) {
        if (argc > 1 && !strcmp(argv[1], "--check-darling")) {
            if (argc != 2 && (argc != 3 || strcmp(argv[2], "--json"))) return usage(2);
            return check_darling(argc == 3, 0);
        }
        const char *prefix = NULL, *values[sizeof options / sizeof options[0]] = {0};
        int i = 1, data = 0;
        while (i < argc && argv[i][0] == '-') {
            const char *flag = argv[i++];
            if (!strcmp(flag, "--")) break;
            if (!strcmp(flag, "-h") || !strcmp(flag, "--help")) return usage(0);
            if (!strcmp(flag, "--app")) return i == argc ? usage(2) : bundle(argc, argv, i - 1, data);
            if (!strcmp(flag, "--data-dir")) {
                if (data || i == argc || !*argv[i]) return usage(2);
                data = i++;
                continue;
            }
            if (!strcmp(flag, "--darling")) {
                if (prefix || i == argc || !*argv[i]) return usage(2);
                prefix = argv[i++];
                continue;
            }
            const struct bx_option *opt = options;
            while (opt->flag && strcmp(flag, opt->flag)) ++opt;
            if (!opt->flag || (!opt->value && i == argc)) return usage(2);
            const char *value = opt->value ? opt->value : argv[i++];
            if (!*value) return usage(2);
            values[opt - options] = value;
        }
        if (i == argc || data) return usage(2);
        for (const struct bx_option *opt = options; opt->flag; ++opt) {
            const char *value = values[opt - options];
            if (!value) continue;
            if (prefix) {
                if (!strcmp(opt->flag, "--children")) {
                    fprintf(stderr, "arm64host: %s requires standalone execution\n", opt->flag);
                    return 2;
                }
                continue;
            }
            if (!strcmp(opt->flag, "--app-container")) {
                if (setenv("X86SIM_A64_GENV_BX_APP_STORE", "1", 1) ||
                    setenv("X86SIM_A64_GENV_HOME", "/var/mobile", 1)) return 126;
            }
            if (!strcmp(opt->flag, "--frame-ring")) {
                char path[sizeof(BX_SIMFB_DIR) + 256];
                if (snprintf(path, sizeof path, BX_SIMFB_DIR "%s", value) >= (int)sizeof path ||
                    setenv("X86SIM_A64_GENV_SIMFB_RING", path, 1)) return usage(2);
            }
            if (setenv(opt->key, value, 1)) { perror("arm64host"); return 126; }
        }
        if (prefix) {
            if (check_darling(0, 1)) return 126;
            return bx_darling_exec(prefix, argc - i, argv + i, options, values);
        }
        argc -= i-1;
        argv[i-1] = argv[0];
        argv += i-1;
    }
    const char *library = getenv("BLOODX86SIM_JIT");
    if (library && *library != '/') {
        fputs("arm64host: BLOODX86SIM_JIT must be an absolute path\n", stderr);
        return 2;
    }
    void *jit = dlopen(library ? library : "libblood_arm64jit.so", RTLD_NOW | RTLD_LOCAL);
    if (!jit) {
        fprintf(stderr, "arm64host: %s\n", dlerror());
        return 127;
    }
    __typeof__(&a64_host_main) entry = dlsym(jit, "a64_host_main");
    if (!entry) {
        fprintf(stderr, "arm64host: %s\n", dlerror());
        return 127;
    }
    return entry(argc, argv, environ, NULL, NULL);
}
