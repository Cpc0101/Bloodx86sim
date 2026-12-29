// Host-side DarwinAPI v1 harness. Check the boundary without requiring mldr.
#define _GNU_SOURCE
#include "arm64host.h"
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *image;
static int denied, opens, ids, reads, invalid;

static int image_open(const char *path, int mode, ...) {
    ++opens;
    if (mode != (0x1000000 | 4) || strcmp(path, image)) ++invalid;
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
    struct bx_darwin_api api = {.version = 1, .symbol = resolve};
    if (a64_host_main(argc, argv, env, NULL, &api) != 0) return 2;
    if (invalid || opens != 1 || ids != 1 || reads != 1) return 3;
    // The path is still readable by Linux. A Darling refusal must stand.
    denied = 1;
    if (a64_host_main(argc, argv, env, NULL, &api) != 127 || opens != 2) return 4;
    api.version = 2;
    if (a64_host_main(argc, argv, env, NULL, &api) != 127 || opens != 2) return 5;
    return 0;
}
