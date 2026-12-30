#define _GNU_SOURCE
#include "loader.h"
#include "storage.h"
#include "spawn.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

// Darwin descriptor numbers index task-private descriptions. Temporary
// files live in anonymous memory objects. No guest path is passed to a
// Linux create, rename, truncate, unlink or device operation.
enum { D_WRITE = 1, D_RDWR = 2, D_NONBLOCK = 4, D_APPEND = 8, D_CREAT = 0x200,
       D_TRUNC = 0x400, D_EXCL = 0x800, D_CLOEXEC = 0x1000000,
       PIPE_CAP = 65536, D_DIRECTORY = 0x100000 };
struct bx_channel {
    int ends[2];
    bool reader, writer, shared;
    size_t start, used;
    uint8_t bytes[PIPE_CAP];
};
static struct bx_folder *folder(struct bx_storage *s, const char *path) {
    for (struct bx_folder *d = s->folders; d; d = d->next)
        if (!d->unlinked && !strcmp(d->path, path)) return d;
    return NULL;
}
static void remove_folder(struct bx_storage *s, struct bx_folder *d) {
    struct bx_folder **slot = &s->folders;
    while (*slot != d) slot = &(*slot)->next;
    *slot = d->next;
    --s->node_count;
    free(d);
}
struct bx_file {
    struct bx_folder *folder;
    struct bx_node *node;
    const struct bx_directory *dir;
    struct bx_channel *pipe;
    struct bx_kqueue *queue;
    struct bx_socket *socket;
    uint64_t pos, guard;
    unsigned guard_mask;
    unsigned flags, refs, socket_ops;
    // One-based mapping to inherited stdin, stdout or stderr. All guest
    // duplicates and redirections share an open description, never a Linux fd.
    unsigned console;
    int lock_fd_plus_one;
    bool nosigpipe;
};

static struct bx_file *get(struct bx_storage *s, uint64_t fd) {
    return fd < BX_FDS ? s->files[fd] : NULL;
}

static uint64_t slot(struct bx_storage *s, uint64_t start) {
    for (uint64_t i = start; i < BX_FDS; ++i)
        if (!s->files[i]) return i;
    return BX_FDS;
}

static void remove_node(struct bx_storage *s, struct bx_node *node) {
    struct bx_node **link = &s->nodes;
    while (*link != node) link = &(*link)->next;
    *link = node->next;
    --s->node_count;
    bx_xattr_clear(node);
    bx_backing_drop(node->backing);
    free(node->path);
    free(node);
}

static void release(struct bx_task *t, struct bx_file *f) {
    if (--f->refs) {
        if (f->socket && f->refs == f->socket_ops) bx_socket_cancel(t, f->socket);
        return;
    }
    if (f->queue) {
        --t->fs->queues;
        bx_kqueue_close(t, f->queue);
    }
    if (f->folder && !--f->folder->opens && f->folder->unlinked) remove_folder(t->fs, f->folder);
    if (f->socket) bx_socket_close(t, f->socket);
    if (f->lock_fd_plus_one) close(f->lock_fd_plus_one - 1);
    if (f->pipe) {
        if (f->pipe->shared) close(f->pipe->ends[!!(f->flags & D_WRITE)]);
        if (f->flags & D_WRITE) f->pipe->writer = false;
        else f->pipe->reader = false;
        if (!f->pipe->writer && !f->pipe->reader) free(f->pipe);
        pthread_cond_broadcast(&t->change);
    } else if (f->node) {
        if (!--f->node->opens && f->node->unlinked) remove_node(t->fs, f->node);
    }
    free(f);
}

int bx_storage_begin(struct bx_task *t) {
    t->fs = calloc(1, sizeof *t->fs);
    if (!t->fs) return -1;
    t->fs->umask = 022;
    for (unsigned i = 0; i < 3; ++i) {
        struct bx_file *f = calloc(1, sizeof *f);
        if (!f) { bx_storage_end(t); t->fs = NULL; return -1; }
        f->refs = 1;
        f->flags = i ? D_WRITE : 0;
        f->console = i + 1;
        t->fs->files[i] = f;
    }
    return 0;
}

void bx_storage_end(struct bx_task *t) {
    struct bx_storage *s = t->fs;
    if (!s) return;
    for (int i = 0; i < BX_FDS; ++i)
        if (s->files[i]) release(t, s->files[i]);
    while (s->nodes) remove_node(s, s->nodes);
    while (s->folders) remove_folder(s, s->folders);
    free(s->frame_stage);
    free(s->aio);
    bx_sharing_close(s);
    free(s);
}

static int make_pipe(struct bx_task *t, uint32_t *ends) {
    struct bx_storage *s = t->fs;
    uint32_t a = slot(s, 0), b = slot(s, a + 1);
    if (b == BX_FDS) return 24;
    struct bx_channel *pipe = calloc(1, sizeof *pipe);
    struct bx_file *in = calloc(1, sizeof *in), *out = calloc(1, sizeof *out);
    if (!pipe || !in || !out) { free(in); free(out); free(pipe); return 12; }
    // An anonymous, nonblocking pair gives fork children normal descriptor
    // inheritance and EOF on last close, without exposing a host fd to them.
    if (t->family) {
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pipe->ends)) {
            free(in); free(out); free(pipe);
            return 24;
        }
        pipe->shared = true;
    }
    pipe->reader = pipe->writer = true;
    in->refs = out->refs = 1;
    in->pipe = out->pipe = pipe;
    out->flags = D_WRITE;
    s->files[a] = in;
    s->files[b] = out;
    ends[0] = a;
    ends[1] = b;
    return 0;
}

static int pipe_io(struct bx_process *p, struct bx_file *f, bool writing,
                   uint64_t addr, size_t n, uint64_t *out) {
    struct bx_channel *ch = f->pipe;
    for (;;) {
        if (ch->shared) {
            if (!bx_access(p, addr, n, writing ? BX_R : BX_W)) return 14;
            ssize_t count = writing ? send(ch->ends[1], p->ram + addr, n, MSG_NOSIGNAL) :
                                      recv(ch->ends[0], p->ram + addr, n, 0);
            if (count >= 0) {
                *out = count;
                pthread_cond_broadcast(&p->task->change);
                return 0;
            }
            if (errno == EPIPE) {
                if (!f->nosigpipe) bx_signal_queue(p, 13);
                return 32;
            }
            if (errno != EAGAIN) return errno == EINTR ? 4 : 5;
            if (f->flags & D_NONBLOCK) return 35;
            if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
            bx_wait(p, NULL);
            continue;
        }
        if (writing && !ch->reader) {
            if (!f->nosigpipe) bx_signal_queue(p, 13);
            return 32;
        }
        if (!writing && !ch->writer && !ch->used) return 0;
        size_t available = writing ? PIPE_CAP - ch->used : ch->used;
        if (available && (!writing || n > 512 || n <= available)) {
            if (n > available) n = available;
            if (!bx_access(p, addr, n, writing ? BX_R : BX_W)) return 14;
            size_t pos = (ch->start + (writing ? ch->used : 0)) % PIPE_CAP;
            size_t part = n < PIPE_CAP - pos ? n : PIPE_CAP - pos;
            if (writing) {
                memcpy(ch->bytes + pos, p->ram + addr, part);
                memcpy(ch->bytes, p->ram + addr + part, n - part);
                ch->used += n;
            } else {
                memcpy(p->ram + addr, ch->bytes + pos, part);
                memcpy(p->ram + addr + part, ch->bytes, n - part);
                ch->start = (ch->start + n) % PIPE_CAP;
                ch->used -= n;
            }
            *out = n;
            pthread_cond_broadcast(&p->task->change);
            return 0;
        }
        if (f->flags & D_NONBLOCK) return 35;
        if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
        bx_wait(p, NULL);
    }
}

// Combine repeated separators before looking up a virtual path. Callers
// pass strings shorter than PATH_MAX. Leave ".." for the normal rejection
// checks and never rewrite the caller's buffer (e.g. mkstemp templates).
static const char *compact_path(const char *path, char result[PATH_MAX]) {
    if (!path || !strstr(path, "//")) return path;
    char *dst = result;
    do {
        *dst++ = *path;
        if (*path == '/') while (path[1] == '/') ++path;
    } while (*path++);
    return result;
}

static bool temporary(struct bx_process *p, const char *path) {
    if (!*path || strstr(path, "/../") || !strcmp(path, "..") ||
        !strncmp(path, "../", 3) || strstr(path, "/./")) return false;
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, "..") || strstr(path, "//")) return false;
    if (leaf == path) return true;
    if (!strncmp(path, "/var/mobile/", 12)) return true;
    if (!strncmp(path, "/tmp/", 5) || !strncmp(path, "/private/tmp/", 13) ||
        !strncmp(path, "/var/tmp/", 9) || !strncmp(path, "/private/var/tmp/", 17)) return true;
    const char *tmp = p->loader->tmpdir;
    size_t n = tmp ? strlen(tmp) : 0;
    while (n && tmp[n-1] == '/') --n;
    return n && !strncmp(path, tmp, n) && path[n] == '/';
}

static struct bx_node *lookup(struct bx_storage *s, const char *path) {
    for (struct bx_node *node = s->nodes; node; node = node->next)
        if (!node->unlinked && !strcmp(node->path, path)) return node;
    return NULL;
}

// A launch proxy may copy its own executable into the private temporary
// directory. Verify the entire file, not only the Mach-O header. The exec
// path below still maps the launcher's original immutable bytes.
int bx_verify_copy(struct bx_process *p, const char *path) {
    char clean[PATH_MAX];
    path = compact_path(path, clean);
    if (!p->origin || !temporary(p, path)) return 2;
    struct bx_node *node = lookup(p->task->fs, path);
    if (!node || !node->backing->owner || node->backing->frame) return 2;
    if (!(node->attr.mode & 0111) || (node->attr.mode & 06000)) return 13;
    if (node->size != (uint64_t)p->origin->identity->st_size) return 8;
    uint8_t buf[16384];
    for (size_t offset = 0; offset < node->size;) {
        size_t len = node->size - offset;
        if (len > sizeof buf) len = sizeof buf;
        ssize_t got = pread(node->backing->fd, buf, len, offset);
        if (got < 0 && errno == EINTR) continue;
        if (got != (ssize_t)len) return 5;
        if (memcmp(buf, p->origin->raw + offset, len)) return 8;
        offset += len;
    }
    return 0;
}

static int new_node(struct bx_storage *s, const char *path, unsigned mode,
                    struct bx_backing *backing, struct bx_node **out) {
    if (s->node_count == BX_MAX_NODES) { bx_backing_drop(backing); return 28; }
    struct bx_node *node = calloc(1, sizeof *node);
    if (!node || !(node->path = strdup(path))) {
        free(node);
        bx_backing_drop(backing);
        return 12;
    }
    node->attr.mode = mode & 07777;
    node->attr.uid = getuid();
    node->attr.gid = getgid();
    node->next = s->nodes;
    node->backing = backing;
    node->ino = ++s->inode + 32;
    s->nodes = *out = node;
    ++s->node_count;
    return 0;
}

static int resize(struct bx_node *node, uint64_t n) {
    if (node->backing->frame) {
        if (node->size && node->size != n) return 13;
        if (n > BX_STORAGE_LIMIT || (n & (BX_PAGE - 1))) return 22;
    } else if (n > BX_FILE_LIMIT) return 27;
    if (n > node->size) {
        if (bx_backing_grow(node->backing, n)) return 28;
    } else if (n < node->size) {
        // Keep the physical backing large enough for outstanding shared
        // mappings. Truncating a host VMA under the guest would raise SIGBUS.
        if (fallocate(node->backing->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                      n, node->size - n)) return 5;
    }
    node->size = n;
    return 0;
}

// A cache or image can be read only when it is already part of this task
// and the open descriptor still names that exact file.
static int import_image(struct bx_process *p, const char *path, struct bx_node **out) {
    struct bx_loader *l = p->loader;
    const struct stat *id = NULL;
    if (l->cache.path && !strcmp(path, (const char *)p->ram + l->cache.path))
        id = &l->cache.identity;
    for (unsigned i = 0; !id && i < l->count; ++i)
        if (!l->images[i].cached && !strcmp(path, l->images[i].path)) id = &l->images[i].identity;
    if (!id) return 2;
    int fd = bx_open_image(p, path);
    struct stat st;
    if (fd < 0) return 2;
    if (fstat(fd, &st) || st.st_dev != id->st_dev || st.st_ino != id->st_ino ||
        st.st_size != id->st_size) { close(fd); return 2; }
    return bx_storage_import(p->task->fs, path, fd, st.st_size, out);
}

// Adopt a read-only description even if registration fails.
int bx_storage_import(struct bx_storage *s, const char *path, int fd, uint64_t size,
                      struct bx_node **out) {
    struct bx_backing *obj = calloc(1, sizeof *obj);
    if (!obj) { close(fd); return 12; }
    obj->refs = 1;
    obj->fd = fd;
    struct bx_node *node;
    int rc = new_node(s, path, 0444, obj, &node);
    if (!rc) {
        node->size = size;
        if (out) *out = node;
    }
    return rc;
}

// Dynamic directories share the regular file quota, but own no file
// backing. An open descriptor pins an unlinked directory until last close.
static int parent_check(struct bx_process *p, const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return 0;
    char name[PATH_MAX];
    size_t n = slash - path;
    if (n >= sizeof name) return 63;
    memcpy(name, path, n);
    name[n] = 0;
    struct bx_storage *s = p->task->fs;
    struct bx_folder *dir = folder(s, name);
    if (dir) return dir->dir.data ? 0 : 30;
    if (bx_directory(name)) return 0;
    if (lookup(s, name)) return 20;
    const char *tmp = p->loader->tmpdir;
    if (tmp && !strncmp(name, tmp, n) && (!tmp[n] || !strcmp(tmp + n, "/"))) return 0;
    return 2;
}

int bx_storage_directory(struct bx_storage *s, const char *path, unsigned mode, bool writable) {
    if (s->node_count >= BX_MAX_NODES) return 28;
    size_t n = strlen(path);
    struct bx_folder *d = calloc(1, sizeof *d + n + 1);
    if (!d) return 12;
    memcpy(d->path, path, n + 1);
    d->dir = (struct bx_directory){d->path, ++s->inode + 32, writable, mode & 07777};
    d->next = s->folders;
    s->folders = d;
    ++s->node_count;
    return 0;
}

// Restored data always lives in a private memfd. Reject duplicate entries
// and orphan paths even if the snapshot was produced by another program.
int bx_storage_restore(struct bx_storage *s, const char *path, unsigned mode, uint64_t size,
                       struct bx_node **out) {
    if (folder(s, path) || lookup(s, path) || bx_directory(path)) return -1;
    const char *slash = strrchr(path, '/');
    if (!slash || slash - path >= PATH_MAX) return -1;
    char parent[PATH_MAX];
    memcpy(parent, path, slash - path);
    parent[slash - path] = 0;
    const struct bx_directory *base = bx_directory(parent);
    struct bx_folder *dir = folder(s, parent);
    if (!(base && base->data) && !(dir && dir->dir.data)) return -1;
    if (!out) return bx_storage_directory(s, path, mode, true);
    if (size > BX_FILE_LIMIT) return -1;
    struct bx_backing *obj = bx_backing_new(s, size);
    if (!obj || new_node(s, path, mode, obj, out)) return -1;
    (*out)->size = size;
    return 0;
}

static int directory_call(struct bx_process *p, const char *path, bool create, unsigned mode) {
    struct bx_storage *s = p->task->fs;
    if (!path) return 14;
    if (!*path) return 2;
    char clean[PATH_MAX];
    path = compact_path(path, clean);
    if (bx_directory(path)) return create ? 17 : 13;
    if (lookup(s, path)) return create ? 17 : 20;
    struct bx_folder *d = folder(s, path);
    size_t n = strlen(path);
    if (create) {
        if (d) return 17;
        if (!temporary(p, path)) return 13;
        int rc = parent_check(p, path);
        if (rc) return rc;
        return bx_storage_directory(s, path, mode & ~s->umask, true);
    }
    if (!d) return 2;
    if (!d->dir.data) return 30;
    for (struct bx_node *node = s->nodes; node; node = node->next)
        if (!node->unlinked && !strncmp(node->path, path, n) && node->path[n] == '/') return 66;
    for (struct bx_folder *sub = s->folders; sub; sub = sub->next)
        if (!sub->unlinked && !strncmp(sub->path, path, n) && sub->path[n] == '/') return 66;
    d->unlinked = true;
    if (!d->opens) remove_folder(s, d);
    return 0;
}

// A staged description is not installed in the task until every spawn
// action has succeeded. Delay truncation and remember newly created nodes.
static int open_description(struct bx_process *p, const char *path, unsigned flags, unsigned mode,
                            unsigned protection, struct bx_file **out, bool *staged_create) {
    struct bx_storage *s = p->task->fs;
    if (!path || !*path) return 2;
    bool created = false;
    if ((flags & 3) == 3) return 22;
    char clean[PATH_MAX];
    path = compact_path(path, clean);
    struct bx_folder *d = folder(s, path);
    const struct bx_directory *dir = d ? &d->dir : bx_directory(path);
    if (dir && (flags & (3 | D_TRUNC))) return 21;
    if (!dir && (flags & D_DIRECTORY)) return lookup(s, path) ? 20 : 2;
    struct bx_node *node = lookup(s, path);
    if (!dir && !node) {
        int rc = import_image(p, path, &node);
        if (rc != 0 && rc != 2) return rc;
    }
    if ((node || dir) && (flags & D_CREAT) && (flags & D_EXCL)) return 17;
    if (!dir && !node && strcmp(path, "/dev/null")) {
        if (!(flags & D_CREAT)) return 2;
        bool frame = s->frame_stage && !strcmp(s->frame_stage, path);
        if (!frame) {
            if (!temporary(p, path)) return 13;
            int err = parent_check(p, path);
            if (err) return err;
        }
        struct bx_backing *obj;
        if (frame) {
            obj = calloc(1, sizeof *obj);
            if (!obj) return 12;
            obj->fd = open("/dev/shm", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
            if (obj->fd < 0) { free(obj); return 5; }
            obj->refs = 1;
            obj->owner = s;
            obj->frame = true;
        } else {
            obj = bx_backing_new(s, 0);
            if (!obj) return 12;
        }
        int rc = new_node(s, path, mode & ~s->umask, obj, &node);
        if (rc) return rc;
        node->protection = protection;
        created = true;
    }
    if (node) {
        if ((flags & (3 | D_TRUNC)) && !node->backing->owner) return 13;
        if ((flags & D_TRUNC) && !staged_create) {
            int err = resize(node, 0);
            if (err) return err;
        }
    }
    struct bx_file *f = calloc(1, sizeof *f);
    if (!f) {
        if (created) remove_node(s, node);
        return 12;
    }
    if (staged_create) *staged_create = created;
    f->node = node;
    f->dir = dir;
    f->folder = d;
    if (d) ++d->opens;
    if (node) ++node->opens;
    f->flags = flags & ~D_CLOEXEC;
    f->refs = 1;
    *out = f;
    return 0;
}

static int open_file(struct bx_process *p, const char *path, unsigned flags, unsigned mode,
                     unsigned protection, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = slot(s, 0);
    if (fd == BX_FDS) return 24;
    int rc = open_description(p, path, flags, mode, protection, &s->files[fd], NULL);
    if (rc) return rc;
    s->cloexec[fd] = !!(flags & D_CLOEXEC);
    *out = fd;
    return 0;
}

// Return Darwin poll bits. Only the three explicitly inherited standard
// streams may be consulted as Linux descriptors.
bool bx_file_periodic(struct bx_process *p, uint64_t fd) {
    struct bx_file *f = get(p->task->fs, fd);
    // Readiness may change outside this task, with no condition broadcast.
    return f && (f->console || (f->pipe && f->pipe->shared));
}
int bx_file_poll(struct bx_process *p, unsigned fd, unsigned events, uint64_t *amount) {
    *amount = 0;
    struct bx_file *f = get(p->task->fs, fd);
    if (!f) return 32;
    if (f->console) {
        struct pollfd item = {(int)f->console - 1, events & 7, 0};
        if (poll(&item, 1, 0) <= 0) return 0;
        int n;
        if ((item.revents & POLLIN) && !ioctl(item.fd, FIONREAD, &n) && n > 0) *amount = n;
        return item.revents & 63;
    }
    if (f->queue) return 0;
    if (f->socket) return bx_socket_poll(f->socket, events, amount);
    if (f->pipe) {
        struct bx_channel *ch = f->pipe;
        if (ch->shared) {
            bool writing = f->flags & D_WRITE;
            struct pollfd item = {ch->ends[writing], events & (writing ? 4 : 1), 0};
            if (poll(&item, 1, 0) <= 0) return 0;
            int bytes = 0;
            if (writing) *amount = (item.revents & POLLOUT) ? 1 : 0;
            else if (!ioctl(item.fd, FIONREAD, &bytes) && bytes > 0) *amount = bytes;
            return item.revents & 63;
        }
        if (f->flags & D_WRITE) {
            *amount = PIPE_CAP - ch->used;
            return !ch->reader ? 8 : *amount ? events & 4 : 0;
        }
        *amount = ch->used;
        return (*amount ? events & 1 : 0) | (!ch->writer ? 16 : 0);
    }
    if (f->node && f->node->size > f->pos) *amount = f->node->size - f->pos;
    return events & 5;
}

int bx_socket_fd(struct bx_process *p, struct bx_socket *s) {
    struct bx_storage *fs = p->task->fs;
    unsigned fd = slot(fs, 0);
    if (fd == BX_FDS) return -1;
    struct bx_file *file = calloc(1, sizeof *file);
    if (!file) return -1;
    file->socket = s;
    file->refs = 1;
    file->flags = D_RDWR;
    fs->files[fd] = file;
    return fd;
}

static int socket_op(struct bx_process *p, struct bx_file *f, int nr, const uint64_t *args, uint64_t *out) {
    // A blocking socket operation releases the task gate. Pin the open
    // description until it returns, even if another thread reuses its fd.
    ++f->refs;
    ++f->socket_ops;
    int err = bx_socket_trap(p, f->socket, f->flags & D_NONBLOCK, f->nosigpipe, nr, args, out);
    --f->socket_ops;
    release(p->task, f);
    return err;
}

int bx_kqueue_open(struct bx_process *p, struct bx_kqueue *queue, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = slot(s, 0);
    if (fd == BX_FDS) return 24;
    struct bx_file *f = calloc(1, sizeof *f);
    if (!f) return 12;
    ++s->queues;
    f->queue = queue;
    f->refs = 1;
    s->files[fd] = f;
    *out = fd;
    return 0;
}

struct bx_kqueue *bx_kqueue_get(struct bx_process *p, uint64_t fd) {
    struct bx_file *f = get(p->task->fs, fd);
    return f ? f->queue : NULL;
}

int bx_file_check(struct bx_process *p, unsigned fd, bool write) {
    struct bx_file *f = get(p->task->fs, fd);
    if (!f || (write ? !(f->flags & 3) : (f->flags & 3) == D_WRITE)) return 9;
    return f->node ? 0 : 29;
}

struct bx_backing *bx_file_backing(struct bx_process *p, int fd, bool write, uint64_t *size) {
    struct bx_file *f = get(p->task->fs, fd);
    if (!f || !f->node || (f->flags & 3) == D_WRITE || (write && !(f->flags & D_RDWR)))
        return NULL;
    *size = f->node->size;
    return f->node->backing;
}

static int io(struct bx_process *p, struct bx_file *f, const uint64_t *x, uint64_t *out,
              bool write, bool positioned) {
    if (f->queue) return 9;
    if (write && (f->guard_mask & 16)) return 1;
    if (f->dir) return 21;
    if (f->console) {
        if (positioned) return 29;
        // A blocking console read releases the task gate. Keep the
        // original description alive across concurrent close/dup2.
        ++f->refs;
        int rc = bx_console_io(p, (int)f->console - 1, f->flags & D_NONBLOCK, write, x, out);
        release(p->task, f);
        return rc;
    }
    if (f->socket) {
        if (positioned) return 29;
        uint64_t args[] = {x[0], x[1], x[2], 0, 0, 0};
        return socket_op(p, f, write ? 133 : 29, args, out);
    }
    if (write ? !(f->flags & 3) : (f->flags & 3) == D_WRITE) return 9;
    uint64_t pos = positioned ? x[3] : f->pos;
    uint64_t addr = bx_strip(x[1]), n = x[2];
    if (n > INT32_MAX) return 22;
    if (!n) return 0;
    if (!bx_access(p, addr, n, write ? BX_R : BX_W)) return 14;
    if (f->pipe) {
        if (positioned) return 29;
        ++f->refs;
        int rc = pipe_io(p, f, write, addr, n, out);
        release(p->task, f);
        return rc;
    }
    if (!f->node) { *out = write ? n : 0; return 0; }
    if (pos > INT64_MAX) return 22;
    struct bx_node *node = f->node;
    ssize_t result;
    if (write) {
        if (!positioned && (f->flags & D_APPEND)) pos = node->size;
        uint64_t limit = node->backing->frame ? node->size : BX_FILE_LIMIT;
        if (pos > limit || n > limit - pos) return 27;
        if (bx_backing_grow(node->backing, pos + n)) return 28;
        result = pwrite(node->backing->fd, p->ram + addr, n, pos);
        if (result > 0 && pos + result > node->size) node->size = pos + result;
    } else {
        if (pos >= node->size) return 0;
        if (n > node->size - pos) n = node->size - pos;
        result = pread(node->backing->fd, p->ram + addr, n, pos);
    }
    if (result < 0) return 5;
    *out = result;
    if (!positioned) f->pos = pos + result;
    return 0;
}

static int file_stat(struct bx_process *p, struct bx_node *node, const struct bx_directory *dir,
                     uint64_t addr, unsigned mode) {
    // Darwin struct stat64. Keep the LP64 padding and 32-bit device fields.
    uint8_t buf[144] = {0};
    if (!bx_access(p, addr, sizeof buf, BX_W)) return 14;
    uint32_t dev = (dir && dir->data) || (node && node->backing->owner) ? 2 : 1, block = BX_DARWIN_PAGE;
    uint16_t bits = node ? 0100000 | node->attr.mode : dir ? 0040000 | dir->mode : mode, links = 1;
    uint64_t ino = node ? node->ino : dir ? dir->inode : 2, size = node ? node->size : 0, blocks = (size + 511) / 512;
    memcpy(buf, &dev, 4);
    memcpy(buf + 4, &bits, 2);
    memcpy(buf + 6, &links, 2);
    memcpy(buf + 8, &ino, 8);
    if (node) {
        memcpy(buf + 16, &node->attr.uid, 4);
        memcpy(buf + 20, &node->attr.gid, 4);
        memcpy(buf + 32, &node->attr.accessed, 16);
        memcpy(buf + 48, &node->attr.modified, 16);
        memcpy(buf + 64, &node->attr.changed, 16);
        memcpy(buf + 80, &node->attr.created, 16);
        memcpy(buf + 116, &node->attr.flags, 4);
    }
    memcpy(buf + 96, &size, 8);
    memcpy(buf + 104, &blocks, 8);
    memcpy(buf + 112, &block, 4);
    memcpy(p->ram + addr, buf, sizeof buf);
    return 0;
}

void bx_child_reaped(struct bx_task *task, uint32_t pid, int status) {
    bx_dispatch_reaped(task, pid);
    struct bx_storage *s = task->fs;
    if (!s || !s->queues) return;
    for (unsigned i = 0; i < BX_FDS; ++i)
        if (s->files[i] && s->files[i]->queue)
            bx_kqueue_exit(s->files[i]->queue, pid, status);
    pthread_cond_broadcast(&task->change);
}

static void close_slot(struct bx_task *task, unsigned fd) {
    struct bx_storage *fs = task->fs;
    struct bx_file *f = fs->files[fd];
    bx_dispatch_forget(task, fd);
    fs->files[fd] = NULL;
    fs->streams[fd] = (struct bx_stdio){0};
    fs->cloexec[fd] = false;
    if (f->node && f->node->backing->owner && !f->node->backing->frame) {
        struct flock unlock = {.l_type = F_UNLCK};
        fcntl(f->node->backing->fd, F_SETLK, &unlock);
    }
    if (fs->queues) {
        for (unsigned i = 0; i < BX_FDS; ++i)
            if (fs->files[i] && fs->files[i]->queue)
                bx_kqueue_forget(fs->files[i]->queue, fd);
    }
    release(task, f);
    pthread_cond_broadcast(&task->change);
}

// Evaluate the whole list in order, including references to earlier dup2
// results. A failed SETEXEC must not close, replace or unlock any descriptor.
int bx_storage_plan(struct bx_process *p, const struct bx_spawn *spec, struct bx_fd_plan *plan) {
    struct bx_storage *s = p->task->fs;
    bool close_on_exec[BX_FDS];
    memcpy(plan->files, s->files, sizeof plan->files);
    memcpy(close_on_exec, s->cloexec, sizeof close_on_exec);
    if (spec->attr.flags & BX_SPAWN_CLOEXEC) memset(close_on_exec, 1, sizeof close_on_exec);
    for (unsigned i = 0; i < spec->list.count; ++i) {
        const struct bx_file_action *a = &spec->list.actions[i];
        if (a->from >= BX_FDS || (a->kind == BX_SPAWN_DUP && a->to >= BX_FDS)) return 9;
        struct bx_file *src = plan->files[a->from];
        if (a->kind == BX_SPAWN_OPEN) {
            if (src && (src->guard_mask & 1)) return 1;
            if (a->to >= spec->list.bytes) return 22;
            struct bx_file *f;
            int err = open_description(p, spec->paths + a->to, a->flags, a->mode, 0,
                                       &f, &plan->created[plan->count]);
            if (err) return err;
            plan->opened[plan->count++] = f;
            plan->files[a->from] = f;
            close_on_exec[a->from] = !!(a->flags & D_CLOEXEC);
            continue;
        }
        if (!src) return 9;
        if (a->kind == BX_SPAWN_CLOSE) {
            if (src->guard_mask & 1) return 1;
            plan->files[a->from] = NULL;
        } else if (a->kind == BX_SPAWN_DUP) {
            struct bx_file *dest = plan->files[a->to];
            if (a->from != a->to && ((src->guard_mask & 2) || (dest && (dest->guard_mask & 1)))) return 1;
            plan->files[a->to] = src;
            close_on_exec[a->to] = false;
        } else if (a->kind == BX_SPAWN_INHERIT) close_on_exec[a->from] = false;
        else return 22;
    }
    for (unsigned i = 0; i < BX_FDS; ++i)
        if (plan->files[i] && (close_on_exec[i] || plan->files[i]->queue)) plan->files[i] = NULL;
    return 0;
}

void bx_storage_discard(struct bx_task *task, const struct bx_fd_plan *plan) {
    for (unsigned i = 0; i < plan->count; ++i) {
        struct bx_file *f = plan->opened[i];
        if (plan->created[i]) f->node->unlinked = true;
        release(task, f);
    }
}

int bx_storage_prepare(const struct bx_fd_plan *plan) {
    for (unsigned i = 0; i < plan->count; ++i) {
        struct bx_file *f = plan->opened[i];
        if (f->node && (f->flags & D_TRUNC)) {
            int error = resize(f->node, 0);
            if (error) return error;
        }
    }
    return 0;
}

void bx_storage_exec(struct bx_task *from, struct bx_task *to, const struct bx_fd_plan *plan) {
    struct bx_storage *s = from->fs;
    // Pin all aliased descriptions before closing their original slots.
    for (unsigned i = 0; i < BX_FDS; ++i)
        if (plan->files[i] && plan->files[i] != s->files[i]) ++plan->files[i]->refs;
    for (unsigned i = 0; i < BX_FDS; ++i) {
        if (s->files[i] && s->files[i] != plan->files[i]) close_slot(from, i);
        s->files[i] = plan->files[i];
        s->cloexec[i] = false;
    }
    for (unsigned i = 0; i < plan->count; ++i) release(from, plan->opened[i]);
    free(s->aio);
    s->aio = NULL;
    bx_sharing_close(s);
    s->pages = NULL;
    s->entry_count = 0;
    memset(s->streams, 0, sizeof s->streams);
    from->fs = to->fs;
    to->fs = s;
}

static int duplicate(struct bx_process *p, struct bx_file *f, uint64_t min, bool exact, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = exact ? min : slot(s, min);
    if (fd >= BX_FDS) return exact ? 9 : 24;
    if ((f->guard_mask & 2) || (s->files[fd] && (s->files[fd]->guard_mask & 1))) return 1;
    ++f->refs;
    if (s->files[fd]) close_slot(p->task, fd);
    s->files[fd] = f;
    *out = fd;
    return 0;
}

// Record locks are process-wide. flock instead needs a fresh open file
// description per guest open, shared by dup and inherited across fork.
// Only private memfds can be locked, never a loaded image or a display.
static int lock_file(struct bx_process *p, struct bx_file *f, unsigned op, uint64_t arg) {
    if (!f->node || !f->node->backing->owner || f->node->backing->frame) return 9;
    int fd = f->node->backing->fd;
    bool block;
    struct flock host = {0};
    struct { int64_t start, len; int32_t pid; int16_t type, whence; } guest;
    if (op) {
        arg = bx_strip(arg);
        if (!bx_access(p, arg, sizeof guest, op == 7 ? BX_R | BX_W : BX_R)) return 14;
        memcpy(&guest, p->ram + arg, sizeof guest);
        if (guest.type < 1 || guest.type > 3 || guest.whence < 0 || guest.whence > 2) return 22;
        if (op != 7 && ((guest.type == 3 && !(f->flags & 3)) ||
                        (guest.type == 1 && (f->flags & 3) == D_WRITE))) return 9;
        host.l_type = guest.type == 1 ? F_RDLCK : guest.type == 2 ? F_UNLCK : F_WRLCK;
        int64_t base = guest.whence == 1 ? f->pos : guest.whence == 2 ? f->node->size : 0;
        if (__builtin_add_overflow(base, guest.start, &host.l_start)) return 84;
        host.l_len = guest.len;
        block = op == 9;
    } else {
        if ((arg & ~4ull) != 1 && (arg & ~4ull) != 2 && (arg & ~4ull) != 8) return 22;
        block = !(arg & 4);
        if (!f->lock_fd_plus_one) {
            char path[48];
            snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
            int handle = open(path, O_RDONLY | O_CLOEXEC);
            if (handle < 0) return 5;
            f->lock_fd_plus_one = handle + 1;
        }
    }
    for (;;) {
        int rc = op ? fcntl(fd, op == 7 ? F_GETLK : F_SETLK, &host) :
                      flock(f->lock_fd_plus_one - 1, (int)arg | LOCK_NB);
        if (!rc) break;
        if (errno != EAGAIN && errno != EACCES) return errno == EINVAL ? 22 : 5;
        if (!block) return 35;
        if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
        bx_wait(p, NULL);
    }
    if (op == 7) {
        guest.type = host.l_type == F_UNLCK ? 2 : host.l_type == F_RDLCK ? 1 : 3;
        if (guest.type != 2) {
            guest.start = host.l_start;
            guest.len = host.l_len;
            guest.whence = 0;
            guest.pid = host.l_pid;
        }
        memcpy(p->ram + arg, &guest, sizeof guest);
    } else pthread_cond_broadcast(&p->task->change);
    return 0;
}

static int control(struct bx_process *p, struct bx_file *f, unsigned fd, unsigned cmd, uint64_t arg, uint64_t *out) {
    switch (cmd) {
    case 0: return duplicate(p, f, arg, false, out);
    case 1: *out = p->task->fs->cloexec[fd]; break;
    case 2: p->task->fs->cloexec[fd] = !!(arg & 1); break;
    case 3: *out = f->flags & (3 | D_APPEND | D_NONBLOCK); break;
    case 4: f->flags = (f->flags & ~(D_APPEND | D_NONBLOCK)) | (arg & (D_APPEND | D_NONBLOCK)); break;
    case 45: case 48: case 51: return f->node ? 0 : 22;
    case 50: {
        if (!f->node || f->node->unlinked) return 2;
        size_t n = strlen(f->node->path) + 1;
        if (n > 1024) return 63;
        if (!bx_access(p, bx_strip(arg), n, BX_W)) return 14;
        memcpy(p->ram + bx_strip(arg), f->node->path, n);
        break;
    }
    case 63: // F_GETPROTECTIONCLASS
        if (!f->node) return 22;
        *out = f->node->protection;
        break;
    case 64: // F_SETPROTECTIONCLASS (metadata only, no device keybag)
        if (!f->node || arg > 7) return 22;
        if (!f->node->backing->owner || f->node->backing->frame) return 13;
        f->node->protection = arg;
        break;
    case 73: f->nosigpipe = !!arg; break;
    case 74: *out = f->nosigpipe; break;
    default: return 22;
    }
    return 0;
}

// Rename anonymous guest files without invalidating existing descriptions.
// A frame is the one special case and can only be linked to its fixed name.
static int move_node(struct bx_process *p, struct bx_node *node, const char *to) {
    struct bx_storage *s = p->task->fs;
    if (!node) return 2;
    if (!to) return 14;
    if (!node->backing->owner) return 13;
    char clean[PATH_MAX];
    to = compact_path(to, clean);
    if (!strcmp(node->path, to)) return 0;
    if (folder(s, to)) return 21;
    if (!node->backing->frame) {
        int err = parent_check(p, to);
        if (err) return err;
    }
    struct bx_node *old = lookup(s, to);
    if (old && (!old->backing->owner || old->backing->frame)) return 13;
    if (node->backing->frame) {
        if (!s->frame_target || strcmp(to, s->frame_target)) return 13;
    } else if (!temporary(p, to) || bx_directory(to) ||
               (s->frame_stage && (!strcmp(to, s->frame_stage) || !strcmp(to, s->frame_target)))) {
        return 13;
    }
    char *name = strdup(to);
    if (!name) return 12;
    if (node->backing->frame) {
        int rc = bx_frame_publish(s, node->backing, node->size);
        if (rc) { free(name); return rc; }
    }
    if (old) {
        old->unlinked = true;
        if (!old->opens) remove_node(s, old);
    }
    free(node->path);
    node->path = name;
    return 0;
}

// Each record follows the LP64 Darwin dirent layout, including a seek
// cookie and an 8-byte-aligned record length. Only virtual nodes are listed.
static const char *member(const char *path, const char *parent) {
    size_t n = strlen(parent);
    if (strncmp(parent, path, n)) return NULL;
    if (n != 1 && path[n++] != '/') return NULL;
    return path[n] && !strchr(path + n, '/') ? path + n : NULL;
}

static int entries(struct bx_process *p, struct bx_file *f, const uint64_t *x, uint64_t *out) {
    if (!f->dir) return 20;
    uint64_t addr = bx_strip(x[1]), size = x[2], base = bx_strip(x[3]);
    if (size > INT32_MAX) return 22;
    if (!bx_access(p, addr, size, BX_W) || (base && !bx_access(p, base, 8, BX_W))) return 14;
    uint64_t start = f->pos, index = 0, used = 0;
    struct bx_node *node = p->task->fs->nodes;
    struct bx_folder *sub = p->task->fs->folders;
    bool removed = f->folder && f->folder->unlinked;
    unsigned dir_index = 0;
    bool directories = true;
    for (;;) {
        const char *name;
        uint64_t ino;
        unsigned type = 4;
        if (index < 2) {
            name = index ? ".." : ".";
            ino = index ? 2 : f->dir->inode;
        } else if (removed) break;
        else if (directories) {
            const struct bx_directory *dir = bx_directory_at(dir_index++);
            if (!dir) { directories = false; continue; }
            name = member(dir->name, f->dir->name);
            if (!name) continue;
            ino = dir->inode;
        } else if (sub) {
            name = sub->unlinked ? NULL : member(sub->path, f->dir->name);
            ino = sub->dir.inode;
            sub = sub->next;
            if (!name) continue;
        } else {
            if (!node) break;
            name = node->unlinked ? NULL : member(node->path, f->dir->name);
            ino = node->ino;
            node = node->next;
            if (!name) continue;
            type = 8;
        }
        if (index++ < start) continue;
        size_t len = strlen(name);
        if (len > 1023) return 63;
        uint16_t bytes = (22 + len + 7) & ~7, n = len;
        if (bytes > size - used) {
            if (!used) return 22;
            break;
        }
        uint8_t *record = p->ram + addr + used;
        memset(record, 0, bytes);
        memcpy(record, &ino, 8);
        memcpy(record + 8, &index, 8);
        memcpy(record + 16, &bytes, 2);
        memcpy(record + 18, &n, 2);
        record[20] = type;
        memcpy(record + 21, name, n);
        used += bytes;
        f->pos = index;
    }
    if (base) memcpy(p->ram + base, &start, 8);
    *out = used;
    return 0;
}

static int open_at(struct bx_process *p, int fd, const char *path, unsigned flags,
                   unsigned mode, unsigned protection, uint64_t *out) {
    char joined[PATH_MAX];
    if (!path) return 14;
    if (!*path) return 2;
    if (fd != -2 && *path != '/') {
        struct bx_file *dir = get(p->task->fs, fd);
        if (!dir) return 9;
        if (!dir->dir) return 20;
        if (dir->folder && dir->folder->unlinked) return 2;
        const char *parent = dir->dir->name;
        if (snprintf(joined, sizeof joined, "%s/%s", !strcmp(parent, "/") ? "" : parent, path)
            >= (int)sizeof joined) return 63;
        path = joined;
    }
    return open_file(p, path, flags, mode, protection, out);
}

int bx_files(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    struct bx_file *f = get(s, x[0]);
    // fclose and socket-pair cleanup pass a single descriptor, not
    // a full register array. Do not access another argument on close.
    if (nr == 6) {
        if (!f) return 9;
        if (f->guard_mask & 1) return 1;
        close_slot(p->task, x[0]);
        return 0;
    }
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]);
    if (nr == 42) {
        uint32_t ends[2];
        int rc = make_pipe(p->task, ends);
        if (!rc) { *out = ends[0]; p->cpu.x[1] = ends[1]; }
        return rc;
    }
    if (nr == 97 || nr == 135) return bx_socket_trap(p, NULL, false, false, nr, x, out);
    if (nr == 34 || nr == 35 || (nr >= 234 && nr <= 241)) {
        if (nr & 1) {
            if (!f) return 9;
            return f->node ? bx_xattr(p, f->node, nr - 1, x, out) : 45;
        }
        char clean[PATH_MAX];
        const char *path = compact_path(bx_string(p, a, PATH_MAX), clean);
        if (!path) return 14;
        struct bx_node *node = lookup(s, path);
        return node ? bx_xattr(p, node, nr, x, out) : 2;
    }
    if (nr == 60) { *out = s->umask; s->umask = a & 0777; return 0; }
    if (nr == 463) return open_at(p, x[0], bx_string(p, b, PATH_MAX), x[2], x[3], 0, out);
    if (nr == 136 || nr == 137)
        return directory_call(p, bx_string(p, a, PATH_MAX), nr == 136, b);
    if (nr == 347) return bx_volumes(p, a, (int32_t)b, out);
    if (nr == 5 || nr == 10 || nr == 33 || nr == 128 || nr == 220 || nr == 221 ||
        nr == 338 || nr == 340 || nr == 345) {
        char clean[PATH_MAX];
        const char *path = compact_path(bx_string(p, a, PATH_MAX), clean);
        if (!path) return 14;
        if (nr == 5) return open_file(p, path, b, x[2], 0, out);
        struct bx_node *node = lookup(s, path);
        if (nr == 128) return move_node(p, node, bx_string(p, b, PATH_MAX));
        if (nr == 10) {
            if (bx_directory(path) || folder(s, path)) return 1;
            if (!node) return bx_socket_unlink(s, path);
            if (!node->backing->owner || node->backing->published) return 13;
            node->unlinked = true;
            if (!node->opens) remove_node(s, node);
            return 0;
        }
        struct bx_folder *d = folder(s, path);
        const struct bx_directory *dir = d ? &d->dir : bx_directory(path);
        if (!dir && !node) {
            int err = import_image(p, path, &node);
            if (err) return err;
        }
        bool data = dir ? dir->data : node->backing->owner != NULL;
        if (nr == 345) return bx_volume(p, b, data);
        if (nr == 33) return (b & 2) && !data ? 13 : 0;
        if (nr == 220 || nr == 221) {
            if (!node) return 45;
            if (nr == 221 && !data) return 30;
            return bx_attributes(p, &node->attr, x, nr == 221);
        }
        return file_stat(p, node, dir, b, 0);
    }
    if (!f) return 9;
    switch (nr) {
    case 3: case 4: case 153: case 154:
        return io(p, f, x, out, nr == 4 || nr == 154, nr >= 153);
    case 29: case 30: case 31: case 32: case 98: case 104: case 105: case 106:
    case 118: case 133: case 134:
        return socket_op(p, f, nr, x, out);
    case 41: return duplicate(p, f, 0, false, out);
    case 90:
        if (a == b) { *out = a; return 0; }
        return duplicate(p, f, b, true, out);
    case 92:
        if (b < 7 || b > 9) return control(p, f, a, b, x[2], out);
        // fall through to guest file locking
        __attribute__((fallthrough));
    case 131: {
        ++f->refs;
        int rc = lock_file(p, f, nr == 131 ? 0 : b, nr == 131 ? b : x[2]);
        release(p->task, f);
        return rc;
    }
    case 95: return f->node ? 0 : 22;
    case 199: {
        if (!f->node || x[2] > 2) return 29;
        int64_t base = x[2] == 0 ? 0 : x[2] == 1 ? f->pos : f->node->size, next;
        if (__builtin_add_overflow(base, (int64_t)x[1], &next) || next < 0) return 22;
        *out = f->pos = next;
        return 0;
    }
    case 201: return !f->node || !(f->flags & 3) ? 9 : resize(f->node, x[1]);
    case 228: case 229:
        if (!f->node) return 45;
        if (nr == 229 && !f->node->backing->owner) return 30;
        return bx_attributes(p, &f->node->attr, x, nr == 229);
    case 339: return file_stat(p, f->node, f->dir, b, f->socket ? 0140666 : f->pipe ? 0010600 : 0020666);
    case 344: return entries(p, f, x, out);
    case 346:
        if (!f->node && !f->dir) return 22;
        return bx_volume(p, b, f->dir ? f->dir->data : f->node->backing->owner != NULL);
    default: return 78;
    }
}

static int uuid_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t a = bx_strip(p->cpu.x[0]), b = bx_strip(p->cpu.x[1]);
    uint8_t bytes[16] = {0};
    if (nr == BX_uuid_generate || nr == BX_uuid_generate_random || nr == BX_uuid_clear || nr == BX_uuid_copy) {
        if (!bx_access(p, a, 16, BX_W)) return 139;
        if (nr == BX_uuid_copy) {
            if (!bx_access(p, b, 16, BX_R)) return 139;
            memcpy(bytes, p->ram + b, 16);
        } else if (nr != BX_uuid_clear) {
            if (getrandom(bytes, 16, 0) != 16) return 126;
            bytes[6] = (bytes[6] & 15) | 64;
            bytes[8] = (bytes[8] & 63) | 128;
        }
        memcpy(p->ram + a, bytes, 16);
        return -1;
    }
    if (!bx_access(p, a, 16, BX_R)) return 139;
    if (nr == BX_uuid_is_null) *out = !memcmp(p->ram + a, bytes, 16);
    else if (nr == BX_uuid_compare) {
        if (!bx_access(p, b, 16, BX_R)) return 139;
        *out = (uint32_t)memcmp(p->ram + a, p->ram + b, 16);
    } else {
        const char *digits = nr == BX_uuid_unparse_lower ? "0123456789abcdef" : "0123456789ABCDEF";
        if (!bx_access(p, b, 37, BX_W)) return 139;
        memcpy(bytes, p->ram + a, 16);
        for (unsigned i = 0; i < 16; ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) p->ram[b++] = '-';
            p->ram[b++] = digits[bytes[i] >> 4];
            p->ram[b++] = digits[bytes[i] & 15];
        }
        p->ram[b] = 0;
    }
    return -1;
}

// Public open variants are variadic on Darwin ARM64 (mode on stack).
// The double-underscore kernel entry has a fixed mode argument in x4.
static int open_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    bool at = nr == BX_openat || nr == BX_openat_dprotected_np;
    bool guarded = nr == BX_guarded_open_np || nr == BX_guarded_open_dprotected_np;
    unsigned flags = x[guarded ? 3 : at ? 2 : 1];
    const char *path = bx_string(p, x[at], PATH_MAX);
    if (!path) return 14;
    unsigned mode = 0, protection = 0;
    if (nr != BX_open && nr != BX_openat && nr != BX_guarded_open_np) {
        protection = x[guarded ? 4 : at ? 3 : 2];
        if (protection > 7) return 22;
    }
    if (flags & D_CREAT) {
        if (nr == BX___open_dprotected_np) mode = x[4];
        else {
            if (!bx_access(p, p->cpu.sp, 4, BX_R)) return 14;
            memcpy(&mode, p->ram + p->cpu.sp, 4);
        }
    }
    uint64_t guard = 0;
    unsigned mask = 0;
    if (guarded) {
        if (!bx_access(p, bx_strip(x[1]), 8, BX_R)) return 14;
        memcpy(&guard, p->ram + bx_strip(x[1]), 8);
        mask = x[2];
        if (!guard || !mask || (mask & ~31u)) return 22;
        flags |= D_CLOEXEC;
    }
    int err = open_at(p, at ? (int)x[0] : -2, path, flags, mode, protection, out);
    if (!err && guarded) {
        struct bx_file *f = get(p->task->fs, *out);
        f->guard = guard;
        f->guard_mask = mask;
    }
    return err;
}

int bx_file_call(struct bx_process *p, enum call nr, uint64_t *out) {
    static const int op[] = {
        [BX_mkdir] = 136, [BX_rmdir] = 137, [BX_getdirentries64] = 344, [BX_umask] = 60,
        [BX_open] = 5, [BX_unlink] = 10, [BX_rename] = 128, [BX_access] = 33, [BX_stat] = 338, [BX_lstat] = 340,
        [BX_fstat] = 339, [BX_fcntl] = 92, [BX_flock] = 131, [BX_dup] = 41, [BX_dup2] = 90, [BX_pread] = 153,
        [BX_pwrite] = 154, [BX_lseek] = 199, [BX_ftruncate] = 201, [BX_fsync] = 95,
        [BX_socket] = 97, [BX_socketpair] = 135, [BX_bind] = 104, [BX_listen] = 106,
        [BX_connect] = 98, [BX_accept] = 30, [BX_getsockname] = 32, [BX_getpeername] = 31,
        [BX_setsockopt] = 105, [BX_getsockopt] = 118, [BX_shutdown] = 134,
        [BX_recvfrom] = 29, [BX_sendto] = 133,
        [BX_chflags] = 34, [BX_fchflags] = 35,
        [BX_getxattr] = 234, [BX_fgetxattr] = 235, [BX_setxattr] = 236, [BX_fsetxattr] = 237,
        [BX_removexattr] = 238, [BX_fremovexattr] = 239, [BX_listxattr] = 240, [BX_flistxattr] = 241,
        [BX_getattrlist] = 220, [BX_setattrlist] = 221, [BX_fgetattrlist] = 228,
        [BX_fsetattrlist] = 229, [BX_statfs] = 345, [BX_fstatfs] = 346, [BX_getfsstat] = 347
    };
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]);
    int err = 0;
    if (nr >= BX_uuid_unparse) return uuid_call(p, nr, out);
    switch (nr) {
    case BX_pipe: {
        uint32_t ends[2];
        if (!bx_access(p, a, 8, BX_W)) return bx_errno(p, out, 14);
        err = make_pipe(p->task, ends);
        if (!err) memcpy(p->ram + a, ends, 8);
        break;
    }
    case BX_inet_pton: case BX_inet_ntop: {
        // Only the address codecs, never a host socket or resolver.
        int family = x[0] == 2 ? AF_INET : x[0] == 30 ? AF_INET6 : -1;
        if (family < 0) {
            bx_errno(p, out, 47);
            if (nr == BX_inet_ntop) *out = 0;
            return -1;
        }
        uint64_t src = bx_strip(x[1]), dest = bx_strip(x[2]);
        uint8_t bytes[16];
        unsigned len = family == AF_INET ? 4 : 16;
        if (nr == BX_inet_pton) {
            const char *text = bx_string(p, src, 4096);
            if (!text || !bx_access(p, dest, len, BX_W)) { err = 14; break; }
            *out = inet_pton(family, text, bytes) == 1;
            if (*out) memcpy(p->ram + dest, bytes, len);
        } else {
            char text[INET6_ADDRSTRLEN];
            if (!bx_access(p, src, len, BX_R)) err = 14;
            else if (!inet_ntop(family, p->ram + src, text, sizeof text) || strlen(text) >= (uint32_t)x[3]) err = 28;
            else if (!bx_access(p, dest, strlen(text) + 1, BX_W)) err = 14;
            else { memcpy(p->ram + dest, text, strlen(text) + 1); *out = x[2]; }
            if (err) { bx_errno(p, out, err); *out = 0; return -1; }
        }
        break;
    }
    case BX_fsctl: case BX_ffsctl: {
        if (x[1] != 0xc0044115u) { err = 25; break; } // FSIOC_FD_ONLY_OPEN_ONCE
        if (nr == BX_fsctl) { err = 22; break; }
        struct bx_file *f = get(p->task->fs, x[0]);
        if (!f) { err = 9; break; }
        if (!f->node || x[3]) { err = 22; break; }
        if (!bx_access(p, bx_strip(x[2]), 4, BX_R | BX_W)) { err = 14; break; }
        // A dup shares the same file description and is not a second open.
        if (f->node->opens > 1) err = 16;
        break;
    }
    case BX_basename: case BX_dirname: {
        const char *path = a ? bx_string(p, a, PATH_MAX) : ".";
        if (!path) { bx_errno(p, out, 14); *out = 0; break; }
        if (!*path) path = ".";
        size_t n = strlen(path);
        while (n > 1 && path[n - 1] == '/') --n;
        size_t end = n;
        while (n && path[n - 1] != '/') --n;
        if (nr == BX_dirname) {
            if (!n) { path = "."; n = 1; }
            while (n > 1 && path[n - 1] == '/') --n;
        } else if (end != n) { path += n; n = end - n; }
        if (n >= 1024) { bx_errno(p, out, 63); *out = 0; break; }
        // Darwin returns thread-local storage, independent of the input.
        *out = p->tls + (nr == BX_dirname ? 10240 : 11264);
        memmove(p->ram + *out, path, n);
        p->ram[*out + n] = 0;
        break;
    }
    case BX_mkdtemp: case BX_mkstemp: {
        const char *path = bx_string(p, a, PATH_MAX);
        size_t n = path ? strlen(path) : 0;
        if (n < 6 || strcmp(path + n - 6, "XXXXXX")) err = 22;
        else if (!bx_access(p, a + n - 6, 6, BX_W)) err = 14;
        else for (unsigned attempt = 0; attempt < 32; ++attempt) {
            uint8_t random[6];
            if (getrandom(random, 6, 0) != 6) { err = 5; break; }
            for (unsigned i = 0; i < 6; ++i)
                p->ram[a + n - 6 + i] = "abcdefghijklmnopqrstuvwxyz0123456789"[random[i] % 36];
            err = nr == BX_mkdtemp ? directory_call(p, path, true, 0700) :
                  open_file(p, path, D_CREAT | D_EXCL | D_RDWR, 0600, 0, out);
            if (err != 17) break;
        }
        if (nr == BX_mkdtemp) {
            if (err) bx_errno(p, out, err);
            *out = err ? 0 : a;
            return -1;
        }
        break;
    }
    case BX_send: case BX_recv: {
        uint64_t args[] = {x[0], x[1], x[2], x[3], 0, 0};
        err = bx_files(p, nr == BX_send ? 133 : 29, args, out);
        break;
    }
    case BX_open: case BX_openat: case BX_open_dprotected_np: case BX_openat_dprotected_np:
    case BX___open_dprotected_np: case BX_guarded_open_np: case BX_guarded_open_dprotected_np:
        err = open_call(p, nr, out);
        break;
    case BX_guarded_close_np: {
        struct bx_file *f = get(p->task->fs, x[0]);
        uint64_t id;
        if (!f) { err = 9; break; }
        if (!bx_access(p, bx_strip(x[1]), 8, BX_R)) { err = 14; break; }
        memcpy(&id, p->ram + bx_strip(x[1]), 8);
        if (!f->guard_mask || id != f->guard) { err = 1; break; }
        close_slot(p->task, x[0]);
        break;
    }
    case BX_creat: {
        uint64_t args[] = {a, D_WRITE | D_CREAT | D_TRUNC, x[1]};
        err = bx_files(p, 5, args, out);
        break;
    }
    case BX_fcntl: {
        uint64_t args[] = {x[0], x[1], 0};
        if (x[1] == 0 || x[1] == 2 || x[1] == 4 || (x[1] >= 7 && x[1] <= 9) || x[1] == 45 || x[1] == 48 ||
            x[1] == 50 || x[1] == 64 || x[1] == 73) {
            if (!bx_access(p, p->cpu.sp, 8, BX_R)) return bx_errno(p, out, 14);
            memcpy(&args[2], p->ram + p->cpu.sp, 8);
        }
        err = bx_files(p, 92, args, out);
        break;
    }
    case BX_getcwd:
        if (!a) a = bx_alloc(p, x[1] ? x[1] : 2, 16);
        if (!a || (x[1] && x[1] < 2) || !bx_access(p, a, 2, BX_W)) break;
        memcpy(p->ram + a, "/", 2);
        *out = a;
        break;
    case BX_isatty: {
        struct bx_file *f = get(p->task->fs, x[0]);
        if (f && f->console && isatty(f->console - 1)) *out = 1;
        else { bx_errno(p, out, f ? 25 : 9); *out = 0; }
        break;
    }
    default: err = bx_files(p, op[nr], x, out); break;
    }
    if (err == 4 && bx_restart(p, false, out)) return -1;
    return err ? bx_errno(p, out, err) : -1;
}
