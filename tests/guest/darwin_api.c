// Host-side DarwinAPI v1 harness. Check the boundary without requiring mldr.
#define _GNU_SOURCE
#include "arm64host.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *image;
static int denied, opens, ids, reads, invalid, last_error;

static int *darwin_errno(void) { return &last_error; }

static int image_open(const char *path, int mode, ...) {
    ++opens;
    if (mode != (0x1000000 | 4)) ++invalid;
    if (!strcmp(path, "/fixtures/guest")) {
        last_error = denied ? EACCES : ENOENT;
        return -1;
    }
    if (!strcmp(path, "/Volumes/SystemRoot/fixtures/guest")) path = image;
    else if (strcmp(path, image)) ++invalid;
    if (denied) last_error = EACCES;
    return denied ? -1 : open(path, O_RDONLY | O_CLOEXEC);
}

static unsigned identity(void) {
    ++ids;
    return 8765;
}

static int kernel(const char *name, void *out, size_t *size, void *input, size_t n) {
    ++reads;
    static const char value[] = "from Darwin";
    if (input || n || strcmp(name, "kern.osrelease") || *size < sizeof value) return -1;
    memcpy(out, value, sizeof value);
    *size = sizeof value;
    return 0;
}

static void *resolve(void *handle, const char *name) {
    if (handle != (void *)-2) ++invalid;
    if (!strcmp(name, "open")) return image_open;
    if (!strcmp(name, "getpid")) return identity;
    if (!strcmp(name, "sysctlbyname")) return kernel;
    if (!strcmp(name, "realpath")) return realpath;
    ++invalid;
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    image = argv[1];
    char *env[] = {NULL};
    struct bx_darwin_api api = {.version = 1, .symbol = resolve, .error = darwin_errno};
    if (a64_host_main(argc, argv, env, NULL, &api) != 0) return 2;
    if (invalid || opens != 1 || ids != 1 || reads != 1) return 3;
    // The path is still readable by Linux. A Darling refusal must stand.
    denied = 1;
    if (a64_host_main(argc, argv, env, NULL, &api) != 127 || opens != 2) return 4;
    api.version = 2;
    if (a64_host_main(argc, argv, env, NULL, &api) != 127 || opens != 2) return 5;
    api.version = 1;
    char *auto_env[] = {"X86SIM_A64_EXE=/fixtures/guest", NULL};
    if (a64_host_main(1, argv + 1, auto_env, NULL, &api) != 127 || opens != 3) return 6;
    denied = 0;
    if (a64_host_main(1, argv + 1, auto_env, NULL, &api) || opens != 5) return 7;
    if (invalid || ids != 2 || reads != 2) return 8;
    return 0;
}
