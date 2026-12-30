// Linux client of an explicitly staged, private Darling installation.
// Only translate paths mldr/Blood will open via Darwin. AOT and profile
// files are read or written by the ELF runtime in the Linux namespace.
#define _GNU_SOURCE
#include "darling_exec.h"
#include "sfbr.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOADER "/libexec/darling/usr/libexec/darling/"
#define ENV_TOOL "/libexec/darling/usr/bin/env"

static bool installed(const char *prefix, const char *name, char *path) {
    struct stat st;
    if (snprintf(path, PATH_MAX, "%s%s", prefix, name) >= PATH_MAX ||
        lstat(path, &st) || !S_ISREG(st.st_mode) || (st.st_mode & 06000) ||
        access(path, R_OK | X_OK)) {
        fprintf(stderr, "arm64host: expected a regular non-setuid executable at %s%s\n", prefix, name);
        return false;
    }
    return true;
}

// Verify the actual library mldr selects, even if the caller has another
// x86Sim installation on PATH. Do not dlopen the file just to check it.
static bool same_jit(const char *staged) {
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n <= 0 || n >= (ssize_t)sizeof path - 1) return false;
    path[n] = 0;
    char *name = strrchr(path, '/');
    if (!name || name - path + sizeof "/libblood_arm64jit.so" > sizeof path) return false;
    strcpy(name, "/libblood_arm64jit.so");
    int a = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    int b = open(staged, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    struct stat sa, sb;
    bool ok = a >= 0 && b >= 0 && !fstat(a, &sa) && !fstat(b, &sb) &&
              S_ISREG(sa.st_mode) && S_ISREG(sb.st_mode) &&
              sa.st_size > 0 && sa.st_size == sb.st_size;
    for (off_t pos = 0; ok && pos < sa.st_size;) {
        unsigned char first[16384], second[16384];
        ssize_t len = pread(a, first, sizeof first, pos);
        if (len <= 0 || pread(b, second, len, pos) != len || memcmp(first, second, len)) ok = false;
        else pos += len;
    }
    if (a >= 0) close(a);
    if (b >= 0) close(b);
    return ok;
}

static bool executable(const char *path) {
    // A universal binary might silently run an x86_64 slice. Only accept
    // thin ARM64 executables on this path, and never run an ELF via env.
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    uint32_t header[8];
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !(st.st_mode & 06000) &&
              !access(path, X_OK) && read(fd, header, sizeof header) == sizeof header &&
              header[0] == 0xfeedfacf && header[1] == 0x100000c && header[3] == 2;
    close(fd);
    return ok;
}

static char *mounted(const char *path, bool list) {
    char *paths = strdup(path), *next = paths, *result = NULL, *part;
    while ((part = strsep(&next, list ? ":" : ""))) {
        char resolved[PATH_MAX], *updated;
        if (!*part || !realpath(part, resolved) || !strcmp(resolved, "/") ||
            (list && strchr(resolved, ':')) ||
            asprintf(&updated, "%s%s/Volumes/SystemRoot%s", result ? result : "",
                     result ? ":" : "", resolved) < 0) {
            free(result);
            result = NULL;
            break;
        }
        free(result);
        result = updated;
    }
    free(paths);
    return result;
}

static bool private_directory(const char *path) {
    if (!path || *path != '/' || !path[1]) return false;
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT;
    return S_ISDIR(st.st_mode) && st.st_uid == getuid() && !(st.st_mode & 0022);
}

int bx_darling_exec(const char *dir, int count, char **args,
                    const struct bx_option *options, const char *const *values) {
    const char *dprefix = getenv("DPREFIX");
    if (!private_directory(dprefix)) {
        fputs("arm64host: set DPREFIX to an absolute private Darling data directory\n", stderr);
        return 2;
    }
    char prefix[PATH_MAX], launcher[PATH_MAX], env[PATH_MAX], file[PATH_MAX];
    if (!realpath(dir, prefix)) { perror("arm64host: Darling installation"); return 2; }
    if (!installed(prefix, "/bin/darling", launcher) ||
        !installed(prefix, "/bin/darlingserver", file) ||
        !installed(prefix, ENV_TOOL, env) ||
        !installed(prefix, LOADER "mldr", file) ||
        !installed(prefix, LOADER "arm64host", file) ||
        !installed(prefix, LOADER "libarm64jit.so", file)) return 126;
    if (!same_jit(file)) {
        fputs("arm64host: Darling JIT differs from this build, use make darling-stage with a fresh STAGE_PREFIX\n", stderr);
        return 126;
    }
    if (!realpath(args[0], file) || !executable(file)) {
        fputs("arm64host: --darling needs an executable thin ARM64 Mach-O\n", stderr);
        return 2;
    }
    size_t n = 0, noptions = 0;
    while (options[noptions].flag) ++noptions;
    // A clean launch passes only the selected guest controls. Avoid
    // forwarding the caller's shell (tokens, loader paths, etc.) to mldr.
    static const char *const guest_keys[] = {
        "BX_XCTEST", "BX_XCTEST_COVERAGE", "BX_XCTEST_ONLY", "BX_XCTEST_SKIP", "BX_UI_DISPLAY",
        "SIMULATOR_MAINSCREEN_WIDTH", "SIMULATOR_MAINSCREEN_HEIGHT", NULL
    };
    size_t nkeys = sizeof guest_keys / sizeof guest_keys[0] - 1;
    // Launcher controls, ring, app and optional guest container settings.
    char **cmd = calloc(noptions + nkeys + 8 + (size_t)count, sizeof(*cmd));
    if (!cmd) return 126;
    cmd[n++] = launcher;
    cmd[n++] = "exec";
    cmd[n++] = env;
    int status = 2;
    for (size_t i = 0; i < nkeys; ++i) {
        const char *value = getenv(guest_keys[i]);
        if (value && *value) {
            if (asprintf(&cmd[n], "X86SIM_A64_GENV_%s=%s", guest_keys[i], value) < 0) {
                status = 126;
                goto done;
            }
            ++n;
        }
    }
    const char *app = getenv("BLOODX86SIM_APP_IMAGE");
    if (app && !strcmp(app, file)) {
        if (asprintf(&cmd[n], "BLOODX86SIM_APP_IMAGE=/Volumes/SystemRoot%s", file) < 0) {
            status = 126;
            goto done;
        }
        ++n;
    }
    for (size_t i = 0; options[i].flag; ++i) {
        const char *value = values[i], *flag = options[i].flag;
        if (!value) continue;
        if (!strcmp(flag, "--app-container")) {
            if (*value != '/') goto done;
            cmd[n] = strdup("X86SIM_A64_GENV_BX_APP_STORE=1");
            if (!cmd[n++]) goto done;
            cmd[n] = strdup("X86SIM_A64_GENV_HOME=/var/mobile");
            if (!cmd[n++]) goto done;
        }
        if (!strcmp(flag, "--frame-ring")) {
            if (asprintf(&cmd[n], "X86SIM_A64_GENV_SIMFB_RING=" BX_SIMFB_DIR "%s", value) < 0) {
                status = 126;
                goto done;
            }
            ++n;
        }
        char *translated = NULL;
        bool list = !strcmp(flag, "--library-path");
        if (list || !strcmp(flag, "--runtime-root") || !strcmp(flag, "--dyld-cache")) {
            value = translated = mounted(value, list);
            if (!value) {
                fprintf(stderr, "arm64host: cannot resolve %s\n", flag);
                goto done;
            }
        } else if ((!strcmp(flag, "--profile") || !strcmp(flag, "--profiler") ||
                    !strcmp(flag, "--aot") || !strcmp(flag, "--shards") ||
                    !strcmp(flag, "--shard-profile") || !strcmp(flag, "--gdb")) && *value != '/') {
            fprintf(stderr, "arm64host: %s needs an absolute Linux path in Darling mode\n", flag);
            goto done;
        }
        int len = asprintf(&cmd[n], "%s=%s", options[i].key, value);
        free(translated);
        if (len < 0) { status = 126; goto done; }
        ++n;
    }
    cmd[n] = mounted(file, false);
    if (!cmd[n]) goto done;
    ++n;
    for (int i = 1; i < count; ++i) cmd[n + i - 1] = args[i];
    status = 126;
    // Use the binary launch interface. No concatenation, shell expansion,
    // compatibility fallback, or implicit use of ~/.darling.
    if (!setenv("DARLING_NONROOT", "1", 1) && !setenv("DARLING_CLEAN_ENV", "1", 1) &&
        !setenv("X86SIM_PREFIX", prefix, 1) && !unsetenv("BLOODX86SIM_COMPAT_JIT"))
        execv(launcher, cmd);
    perror("arm64host: cannot start Darling");
done:
    while (n > 3) free(cmd[--n]);
    free(cmd);
    return status;
}
