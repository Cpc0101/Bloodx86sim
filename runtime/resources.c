// App resources are registered once at launch, before running the first
// initializer. Guest filenames never select an ELF host path. No host
// directory or descriptor is exposed via the guest descriptor table.
#define _GNU_SOURCE
#include "loader.h"
#include "storage.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct bundle {
    struct bx_storage *fs;
    char path[PATH_MAX];
    struct stat profile;
    unsigned count;
    uint64_t bytes;
    bool check_profile;
};

static int child_path(struct bundle *b, size_t parent, const char *name) {
    size_t n = strlen(name);
    if (!n || parent + 1 + n >= sizeof b->path) return -1;
    b->path[parent] = '/';
    memcpy(b->path + parent + 1, name, n + 1);
    return 0;
}

static int add_file(struct bundle *b, int dir, const char *name, bool metadata) {
    struct stat before, st;
    if (fstatat(dir, name, &before, AT_SYMLINK_NOFOLLOW) || !S_ISREG(before.st_mode)) return -1;
    int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (st.st_mode & 06000) ||
        st.st_ino != before.st_ino || st.st_dev != before.st_dev ||
        st.st_size < 0 || st.st_size > (metadata ? 4 << 20 : BX_FILE_LIMIT) ||
        (!metadata && (b->bytes += st.st_size) > (128u << 20)) ||
        (b->check_profile && st.st_dev == b->profile.st_dev && st.st_ino == b->profile.st_ino)) {
        close(fd);
        return -1;
    }
    return bx_storage_import(b->fs, b->path, fd, st.st_size, NULL);
}

static int resources(struct bundle *b, int parent, const char *name, unsigned depth) {
    if (depth > 16) return -1;
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return !depth && errno == ENOENT ? 0 : -1;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return -1; }
    size_t length = strlen(b->path);
    int result = bx_storage_directory(b->fs, b->path, 0555, false);
    while (!result) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { if (errno) result = -1; break; }
        const char *leaf = entry->d_name;
        if (!strcmp(leaf, ".") || !strcmp(leaf, "..")) continue;
        struct stat st;
        if (++b->count > 192 || child_path(b, length, leaf) ||
            fstatat(fd, leaf, &st, AT_SYMLINK_NOFOLLOW)) result = -1;
        else if (S_ISDIR(st.st_mode)) result = resources(b, fd, leaf, depth + 1);
        else result = add_file(b, fd, leaf, false);
    }
    closedir(dir);
    return result;
}

int bx_bundle_begin(struct bx_process *p, char **env, const char *profile) {
    const char *image = bx_env(env, "BLOODX86SIM_APP_IMAGE");
    if (!image) return 0;
    struct bundle b = {.fs = p->task->fs};
    const char *slash = strrchr(image, '/');
    if (!slash || slash - image < 5 || strncasecmp(slash - 4, ".app", 4) ||
        slash - image >= PATH_MAX || strcmp(p->loader->images[0].path, image)) return -1;
    size_t n = slash - image;
    memcpy(b.path, image, n);
    // The Linux launcher maps only the checked executable under SystemRoot.
    // Match the exact guest path above and the opened executable identity
    // below before accepting a single resource from its parent directory.
    const char *host = b.path;
    if (p->api) {
        static const char mount[] = "/Volumes/SystemRoot";
        if (strncmp(host, "/Volumes/SystemRoot/", sizeof mount)) return -1;
        host += sizeof mount - 1;
    }
    int root = bx_open_canonical(host, O_PATH | O_DIRECTORY);
    if (root < 0) return -1;
    const struct stat *identity = p->origin->identity;
    struct stat st;
    b.check_profile = profile && !stat(profile, &b.profile);
    int error = fstatat(root, slash + 1, &st, AT_SYMLINK_NOFOLLOW) ||
                !S_ISREG(st.st_mode) || st.st_ino != identity->st_ino || st.st_dev != identity->st_dev ||
                bx_storage_directory(b.fs, b.path, 0555, false) ||
                child_path(&b, n, "Info.plist") || add_file(&b, root, "Info.plist", true) ||
                child_path(&b, n, "Resources") || resources(&b, root, "Resources", 0);
    close(root);
    return error;
}
