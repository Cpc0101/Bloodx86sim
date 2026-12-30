#define _GNU_SOURCE
#include "loader.h"
#include "storage.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <unistd.h>

// One locked directory per bundle. Guest path components are records in a
// private snapshot and are never used as host file names. The in-memory
// filesystem remains authoritative until a successful application exit.
static const char filename[] = "Application.bxdata";
static const char magic[8] = "BXDATA01";
struct bx_container {
    int dir;
    struct stat previous;
    uint64_t checksum;
};
struct header {
    char magic[8];
    uint32_t count, reserved;
    uint64_t checksum;
};
struct record {
    uint32_t length, kind, protection, xattrs;
    uint64_t bytes;
    struct bx_attributes attr;
};
enum { DIRECTORY = 1, FILE_DATA = 2, MAX_SNAPSHOT = BX_STORAGE_LIMIT + (2 << 20) };
_Static_assert(sizeof(struct record) == 152 && sizeof(struct header) == 24, "snapshot ABI");

static bool persistent(const char *p) {
    return !strncmp(p, "/var/mobile/Documents/", 22) ||
        (!strncmp(p, "/var/mobile/Library/", 20) && strcmp(p, "/var/mobile/Library/Caches") &&
         strncmp(p, "/var/mobile/Library/Caches/", 27));
}
static bool valid(const char *path) {
    if (!persistent(path)) return false;
    for (const char *p = path + 1; ; ) {
        size_t n = strcspn(p, "/");
        if (!n || (n == 1 && *p == '.') || (n == 2 && !memcmp(p, "..", 2))) return false;
        if (!p[n]) return true;
        p += n + 1;
    }
}

// A bounded stream avoids a second resident copy of large documents.
// The checksum detects damaged files. It does not authenticate data.
struct stream {
    int fd;
    bool writing;
    uint64_t hash;
    off_t at, limit;
};

static int transfer(int fd, void *bytes, size_t size, off_t at, bool writing) {
    uint8_t *p = bytes;
    while (size) {
        ssize_t n = writing ? pwrite(fd, p, size, at) : pread(fd, p, size, at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        size -= n;
        p += n;
        at += n;
    }
    return 0;
}
static int block(struct stream *s, void *bytes, size_t size) {
    if (size > (uint64_t)(s->limit - s->at) ||
        transfer(s->fd, bytes, size, s->at, s->writing)) return -1;
    const uint8_t *p = bytes;
    for (size_t i = 0; i < size; ++i) s->hash = (s->hash ^ p[i]) * UINT64_C(1099511628211);
    s->at += size;
    return 0;
}
static int file_contents(struct stream *s, const struct bx_node *node) {
    uint8_t buffer[16384];
    int fd = node->backing->fd;
    for (uint64_t at = 0; at < node->size;) {
        size_t n = node->size - at;
        if (n > sizeof buffer) n = sizeof buffer;
        if ((s->writing && transfer(fd, buffer, n, at, false)) || block(s, buffer, n) ||
            (!s->writing && transfer(fd, buffer, n, at, true))) return -1;
        at += n;
    }
    return 0;
}
static int restore_attributes(struct stream *s, struct bx_node *node, unsigned count) {
    struct bx_storage *fs = node->backing->owner;
    struct bx_xattr **tail = &node->xattrs;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t field[2];
        if (block(s, field, sizeof field) || !field[0] || field[0] >= sizeof((*tail)->name) ||
            field[1] > BX_FILE_LIMIT || sizeof **tail + field[1] > BX_STORAGE_LIMIT - fs->capacity)
            return -1;
        struct bx_xattr *item = calloc(1, sizeof *item + field[1]);
        if (!item) return -1;
        item->n = field[1];
        fs->capacity += sizeof *item + item->n;
        *tail = item;
        if (block(s, item->name, field[0]) || strlen(item->name) != field[0] ||
            block(s, item->bytes, item->n)) return -1;
        for (struct bx_xattr *other = node->xattrs; other != item; other = other->next)
            if (!strcmp(item->name, other->name)) return -1;
        tail = &item->next;
    }
    return 0;
}
static int restore(struct bx_storage *fs, int fd, off_t size, uint64_t *hash) {
    struct header h;
    if (size < (off_t)sizeof h || size > MAX_SNAPSHOT || transfer(fd, &h, sizeof h, 0, false) ||
        memcmp(h.magic, magic, 8) || h.reserved || h.count > BX_MAX_NODES - fs->node_count)
        return -1;
    struct stream s = {fd, false, UINT64_C(14695981039346656037), sizeof h, size};
    for (unsigned i = 0; i < h.count; ++i) {
        struct record r;
        char name[PATH_MAX];
        if (block(&s, &r, sizeof r) || !r.length || r.length >= sizeof name ||
            block(&s, name, r.length) || memchr(name, 0, r.length)) return -1;
        name[r.length] = 0;
        if (!valid(name) || r.attr.mode > 07777 || r.bytes > BX_FILE_LIMIT ||
            r.protection > 7 || r.xattrs > 128) return -1;
        if (r.kind == DIRECTORY) {
            if (r.bytes || r.xattrs || r.protection ||
                bx_storage_restore(fs, name, r.attr.mode, 0, NULL)) return -1;
        } else {
            struct bx_node *node;
            if (r.kind != FILE_DATA || bx_storage_restore(fs, name, r.attr.mode, r.bytes, &node))
                return -1;
            node->attr = r.attr;
            node->protection = r.protection;
            if (file_contents(&s, node) || restore_attributes(&s, node, r.xattrs)) return -1;
        }
    }
    if (s.at != size || h.checksum != s.hash) return -1;
    *hash = s.hash;
    return 0;
}

struct item {
    char *path;
    const struct bx_node *node;
    unsigned mode;
};
static int order(const void *left, const void *right) {
    const struct item *a = left, *b = right;
    return strcmp(a->path, b->path);
}

static int save(struct bx_storage *fs, int fd, uint64_t *hash) {
    struct header h = {0};
    memcpy(h.magic, magic, 8);
    struct item items[BX_MAX_NODES];
    for (struct bx_folder *d = fs->folders; d; d = d->next)
        if (!d->unlinked && d->dir.data && persistent(d->path))
            items[h.count++] = (struct item){d->path, NULL, d->dir.mode};
    for (struct bx_node *n = fs->nodes; n; n = n->next)
        if (!n->unlinked && n->backing->owner && !n->backing->frame && persistent(n->path))
            items[h.count++] = (struct item){n->path, n, n->attr.mode};
    // Lexicographic order puts a directory before any of its children.
    qsort(items, h.count, sizeof *items, order);
    struct stream s = {fd, true, UINT64_C(14695981039346656037), sizeof h, MAX_SNAPSHOT};
    for (unsigned i = 0; i < h.count; ++i) {
        const struct bx_node *n = items[i].node;
        char *path = items[i].path;
        if (!valid(path)) return -1;
        struct record r = {.length = strlen(path), .kind = n ? FILE_DATA : DIRECTORY};
        r.attr.mode = items[i].mode;
        if (n) {
            r.bytes = n->size;
            r.protection = n->protection;
            r.attr = n->attr;
            for (struct bx_xattr *a = n->xattrs; a; a = a->next) ++r.xattrs;
        }
        if (block(&s, &r, sizeof r) || block(&s, path, r.length)) return -1;
        if (!n) continue;
        if (file_contents(&s, n)) return -1;
        for (struct bx_xattr *a = n->xattrs; a; a = a->next) {
            uint32_t field[2] = {strlen(a->name), a->n};
            if (block(&s, field, sizeof field) || block(&s, a->name, field[0]) ||
                block(&s, a->bytes, a->n)) return -1;
        }
    }
    *hash = h.checksum = s.hash;
    return transfer(fd, &h, sizeof h, 0, true);
}

static bool same(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static bool conflicts(const struct stat *directory, const char *name) {
    if (!name) return false;
    const char *slash = strrchr(name, '/');
    if (strcmp(slash ? slash + 1 : name, filename)) return false;
    char *parent = slash ? strndup(name, slash == name ? 1 : (size_t)(slash - name)) : strdup(".");
    struct stat st;
    bool result = !parent || stat(parent, &st) || same(directory, &st);
    free(parent);
    return result;
}

int bx_container_begin(struct bx_process *p, char **env) {
    const char *path = bx_env(env, "BLOODX86SIM_CONTAINER");
    if (!path) return 0;
    struct bx_storage *fs = p->task->fs;
    struct bx_container *c = calloc(1, sizeof *c);
    if (!c) return -1;
    c->dir = bx_open_canonical(path, O_RDONLY | O_DIRECTORY);
    struct stat dir;
    if (!bx_env(env, "BLOODX86SIM_APP_IMAGE") || c->dir < 0 || fstat(c->dir, &dir) ||
        dir.st_uid != geteuid() || (dir.st_mode & 0077) ||
        conflicts(&dir, bx_env(env, "BLOODX86SIM_PROFILE")) ||
        conflicts(&dir, bx_env(env, "BLOODX86SIM_SHARD_PROFILE")) ||
        conflicts(&dir, bx_env(env, "BLOODX86SIM_PROFILER")) ||
        conflicts(&dir, bx_env(env, "BLOODX86SIM_GDB"))) {
        fputs("blood arm64host: expected a private app data directory without output conflicts\n", stderr);
        goto fail;
    }
    if (flock(c->dir, LOCK_EX | LOCK_NB)) {
        fputs("blood arm64host: app data directory is busy or cannot be locked\n", stderr);
        goto fail;
    }
    if (!fstatat(c->dir, filename, &c->previous, AT_SYMLINK_NOFOLLOW)) {
        int fd = -1;
        if (S_ISREG(c->previous.st_mode) && c->previous.st_nlink == 1 &&
            c->previous.st_uid == geteuid() && !(c->previous.st_mode & 06077))
            fd = openat(c->dir, filename, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        struct stat st;
        int bad = fd < 0 || fstat(fd, &st) || !same(&c->previous, &st) ||
                  restore(fs, fd, st.st_size, &c->checksum);
        if (fd >= 0) close(fd);
        if (bad) {
            fputs("blood arm64host: invalid, unsafe or oversized app data snapshot\n", stderr);
            goto fail;
        }
    } else if (errno != ENOENT) goto fail;
    fs->container = c;
    return 0;
fail:
    if (c->dir >= 0) close(c->dir);
    free(c);
    return -1;
}

static int commit(struct bx_storage *fs, struct bx_container *c) {
    char stage[64];
    uint64_t nonce;
    if (getrandom(&nonce, sizeof nonce, 0) != sizeof nonce) return -1;
    snprintf(stage, sizeof stage, ".bxdata-%016llx", (unsigned long long)nonce);
    int fd = openat(c->dir, stage, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    uint64_t hash = 0;
    int rc = save(fs, fd, &hash);
    bool changed = !c->previous.st_ino || hash != c->checksum;
    if (!rc && changed) rc = fsync(fd);
    if (close(fd)) rc = -1;
    if (!rc && changed) {
        if (c->previous.st_ino) {
            struct stat st;
            rc = fstatat(c->dir, filename, &st, AT_SYMLINK_NOFOLLOW) ||
                 !same(&st, &c->previous) || st.st_nlink != 1 ||
                 st.st_ctim.tv_sec != c->previous.st_ctim.tv_sec ||
                 st.st_ctim.tv_nsec != c->previous.st_ctim.tv_nsec ||
                 renameat(c->dir, stage, c->dir, filename);
        } else rc = renameat2(c->dir, stage, c->dir, filename, RENAME_NOREPLACE);
        if (!rc) return fsync(c->dir);
    }
    unlinkat(c->dir, stage, 0);
    return rc;
}

// Run only on the original process after its workers and children exit.
// A crash, failed test or nonzero program exit preserves the old snapshot.
int bx_container_end(struct bx_task *t, int status) {
    struct bx_container *c = t->fs ? t->fs->container : NULL;
    if (!c) return status;
    if (!status && commit(t->fs, c)) {
        fputs("blood arm64host: could not commit app data snapshot\n", stderr);
        status = 126;
    }
    close(c->dir);
    free(c);
    t->fs->container = NULL;
    return status;
}
