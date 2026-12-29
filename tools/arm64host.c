// Standalone ELF client of the same entry point that Darling looks up.
// Provide a checked standalone loader. mldr calls the library directly
// with its own image and arguments and never goes through this CLI.
#define _GNU_SOURCE
#include "arm64host.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const struct option {
    const char *flag, *key, *value;
} options[] = {
    {"--gdb", "BLOODX86SIM_GDB", NULL},
    {"--profiler", "BLOODX86SIM_PROFILER", NULL},
    {"--sample-us", "BLOODX86SIM_SAMPLE_US", NULL},
    {"--profile", "BLOODX86SIM_PROFILE", NULL},
    {"--aot", "BLOODX86SIM_AOT", NULL},
    {"--shard-profile", "BLOODX86SIM_SHARD_PROFILE", NULL},
    {"--shards", "BLOODX86SIM_SHARDS", NULL},
    {"--dyld-cache", "BLOODX86SIM_DYLD_CACHE", NULL},
    {"--library-path", "BLOODX86SIM_LIBRARY_PATH", NULL},
    {"--compilers", "BLOODX86SIM_COMPILERS", NULL},
    {"--parallel", "BLOODX86SIM_PARALLEL", NULL},
    {"--objc-cache", "BLOODX86SIM_OBJC_CACHE", NULL},
    {"--no-fma", "BLOODX86SIM_NO_FMA", "1"},
    {"--stats", "BLOODX86SIM_STATS", "1"},
    {NULL, NULL, NULL}
};

static int usage(int code) {
    fputs("usage: arm64host [OPTIONS] [--] FILE [ARG ...]\n"
          "  --gdb UNIX_SOCKET             wait for a local GDB connection\n"
          "  --profiler NEW.json           export guest CPU stacks for Speedscope\n"
          "  --sample-us N                 sampling interval (10..1000000, default 1000)\n"
          "  --aot FILE.baot               load trusted executable translations\n"
          "  --profile TRACE.live          collect single-image AOT feedback\n"
          "  --dyld-cache CACHE            map a Simulator shared cache\n"
          "  --library-path DIRECTORY      search for guest libraries\n"
          "  --shards DIRECTORY            load a trusted AOT catalog on demand\n"
          "  --shard-profile TRACE.live    collect feedback for the catalog\n"
          "  --compilers N                 background compiler threads (0..8)\n"
          "  --parallel 0|1                batch ready guest threads\n"
          "  --objc-cache high16          enable the Simulator libobjc cache layout\n"
          "  --no-fma                      disable native FMA for this run\n"
          "  --stats                       write dispatch metrics to stderr\n",
          code ? stderr : stdout);
    return code;
}

int main(int argc, char **argv) {
    if (!getenv("X86SIM_A64_EXE")) {
        int i = 1;
        while (i < argc && argv[i][0] == '-') {
            const char *flag = argv[i++];
            if (!strcmp(flag, "--")) break;
            if (!strcmp(flag, "-h") || !strcmp(flag, "--help")) return usage(0);
            const struct option *opt = options;
            while (opt->flag && strcmp(flag, opt->flag)) ++opt;
            if (!opt->flag || (!opt->value && i == argc)) return usage(2);
            const char *value = opt->value ? opt->value : argv[i++];
            if (!*value) return usage(2);
            if (setenv(opt->key, value, 1)) { perror("arm64host"); return 126; }
        }
        if (i == argc) return usage(2);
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
