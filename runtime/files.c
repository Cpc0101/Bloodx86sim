#define _GNU_SOURCE
#include "loader.h"
#include "storage.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <unistd.h>

// Darwin descriptor numbers index task-private descriptions. Temporary
// files live in anonymous memory objects. No guest path is passed to a
// Linux create, rename, truncate, unlink or device operation.
enum { D_WRITE = 1, D_RDWR = 2, D_NONBLOCK = 4, D_APPEND = 8, D_CREAT = 0x200,
       D_TRUNC = 0x400, D_EXCL = 0x800, D_CLOEXEC = 0x1000000,
       PIPE_CAP = 65536, MAX_NODES = 256 };
struct bx_node {
    struct bx_node *next;
    struct bx_backing *backing;
    char *path;
    uint64_t ino, size;
    unsigned opens, mode;
    bool unlinked;
};
struct bx_channel {
    bool reader, writer;
    size_t start, used;
    uint8_t bytes[PIPE_CAP];
};
struct bx_file {
    struct bx_node *node;
    struct bx_channel *pipe;
    struct bx_kqueue *queue;
    uint64_t pos;
    unsigned flags, refs;
    bool nosigpipe;
};

static struct bx_file *get(struct bx_storage *s, uint64_t fd) {
    return fd < BX_FDS ? s->files[fd] : NULL;
}

static uint64_t slot(struct bx_storage *s, uint64_t start) {
    for (uint64_t i = start < 3 ? 3 : start; i < BX_FDS; ++i)
        if (!s->files[i]) return i;
    return 0;
}

static void remove_node(struct bx_storage *s, struct bx_node *node) {
    struct bx_node **link = &s->nodes;
    while (*link != node) link = &(*link)->next;
    *link = node->next;
    --s->node_count;
    bx_backing_drop(node->backing);
    free(node->path);
    free(node);
}

static void release(struct bx_task *t, struct bx_file *f) {
    if (--f->refs) return;
    if (f->queue) bx_kqueue_close(t, f->queue);
    if (f->pipe) {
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
    return t->fs ? 0 : -1;
}

void bx_storage_end(struct bx_task *t) {
    struct bx_storage *s = t->fs;
    if (!s) return;
    for (int i = 3; i < BX_FDS; ++i)
        if (s->files[i]) release(t, s->files[i]);
    while (s->nodes) remove_node(s, s->nodes);
    free(s->aio);
    bx_sharing_close(s);
    free(s);
}

static int make_pipe(struct bx_task *t, uint32_t *ends) {
    struct bx_storage *s = t->fs;
    uint32_t a = slot(s, 3), b = slot(s, a + 1);
    if (!a || !b) return 24;
    struct bx_channel *pipe = calloc(1, sizeof *pipe);
    struct bx_file *in = calloc(1, sizeof *in), *out = calloc(1, sizeof *out);
    if (!pipe || !in || !out) { free(in); free(out); free(pipe); return 12; }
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

static bool temporary(struct bx_process *p, const char *path) {
    if (!*path || strstr(path, "/../") || !strcmp(path, "..") ||
        !strncmp(path, "../", 3) || strstr(path, "/./")) return false;
    if (!strchr(path, '/')) return true;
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

static int new_node(struct bx_storage *s, const char *path, unsigned mode,
                    struct bx_backing *backing, struct bx_node **out) {
    if (s->node_count == MAX_NODES) { bx_backing_drop(backing); return 28; }
    struct bx_node *node = calloc(1, sizeof *node);
    if (!node || !(node->path = strdup(path))) {
        free(node);
        bx_backing_drop(backing);
        return 12;
    }
    node->mode = mode;
    node->next = s->nodes;
    node->backing = backing;
    node->ino = ++s->inode + 10;
    s->nodes = *out = node;
    ++s->node_count;
    return 0;
}

static int resize(struct bx_node *node, uint64_t n) {
    if (n > BX_FILE_LIMIT) return 27;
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
    struct bx_backing *obj = calloc(1, sizeof *obj);
    if (!obj) { close(fd); return 12; }
    obj->refs = 1;
    obj->fd = fd;
    int rc = new_node(p->task->fs, path, 0100444, obj, out);
    if (!rc) (*out)->size = st.st_size;
    return rc;
}

static int open_file(struct bx_process *p, const char *path, unsigned flags, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = slot(s, 3);
    if (!fd) return 24;
    if ((flags & 3) == 3) return 22;
    struct bx_node *node = lookup(s, path);
    if (!node) {
        int rc = import_image(p, path, &node);
        if (rc != 0 && rc != 2) return rc;
    }
    if (node && (flags & D_CREAT) && (flags & D_EXCL)) return 17;
    if (!node && strcmp(path, "/dev/null")) {
        if (!(flags & D_CREAT)) return 2;
        if (!temporary(p, path)) return 13;
        struct bx_backing *obj = bx_backing_new(s, 0);
        if (!obj) return 12;
        int rc = new_node(s, path, 0100600, obj, &node);
        if (rc) return rc;
    }
    if (node) {
        if ((flags & (3 | D_TRUNC)) && !node->backing->owner) return 13;
        if ((flags & D_TRUNC) && resize(node, 0)) return 5;
    }
    struct bx_file *f = calloc(1, sizeof *f);
    if (!f) return 12;
    f->node = node;
    if (node) ++node->opens;
    f->flags = flags;
    f->refs = 1;
    s->files[fd] = f;
    *out = fd;
    return 0;
}

// Return Darwin poll bits. Only the three explicitly inherited standard
// streams may be consulted as Linux descriptors.
int bx_file_poll(struct bx_process *p, unsigned fd, unsigned events, uint64_t *amount) {
    *amount = 0;
    if (fd <= 2) {
        if (p->task->closed_stdio & (1u << fd)) return 32;
        struct pollfd pollfd = {(int)fd, events & 7, 0};
        if (poll(&pollfd, 1, 0) <= 0) return 0;
        return pollfd.revents & 63;
    }
    struct bx_file *f = get(p->task->fs, fd);
    if (!f) return 32;
    if (f->queue) return 0;
    if (f->pipe) {
        struct bx_channel *ch = f->pipe;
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

int bx_kqueue_open(struct bx_process *p, struct bx_kqueue *queue, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = slot(s, 3);
    if (!fd) return 24;
    struct bx_file *f = calloc(1, sizeof *f);
    if (!f) return 12;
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
        if (pos > BX_FILE_LIMIT || n > BX_FILE_LIMIT - pos) return 27;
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

static int file_stat(struct bx_process *p, struct bx_node *node, uint64_t addr, unsigned mode) {
    // Darwin struct stat64. Keep the LP64 padding and 32-bit device fields.
    uint8_t buf[144] = {0};
    if (!bx_access(p, addr, sizeof buf, BX_W)) return 14;
    uint32_t dev = 1, block = BX_DARWIN_PAGE;
    uint16_t bits = node ? node->mode : mode, links = 1;
    uint64_t ino = node ? node->ino : 2, size = node ? node->size : 0, blocks = (size + 511) / 512;
    memcpy(buf, &dev, 4);
    memcpy(buf + 4, &bits, 2);
    memcpy(buf + 6, &links, 2);
    memcpy(buf + 8, &ino, 8);
    memcpy(buf + 96, &size, 8);
    memcpy(buf + 104, &blocks, 8);
    memcpy(buf + 112, &block, 4);
    memcpy(p->ram + addr, buf, sizeof buf);
    return 0;
}

static int duplicate(struct bx_process *p, struct bx_file *f, uint64_t min, bool exact, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t fd = exact ? min : slot(s, min);
    if (fd < 3 || fd >= BX_FDS) return exact ? 9 : 24;
    ++f->refs;
    if (s->files[fd]) release(p->task, s->files[fd]);
    s->files[fd] = f;
    *out = fd;
    return 0;
}

static int control(struct bx_process *p, struct bx_file *f, unsigned cmd, uint64_t arg, uint64_t *out) {
    switch (cmd) {
    case 0: return duplicate(p, f, arg, false, out);
    case 1: *out = !!(f->flags & D_CLOEXEC); break;
    case 2: f->flags = (f->flags & ~D_CLOEXEC) | ((arg & 1) ? D_CLOEXEC : 0); break;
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
    case 73: f->nosigpipe = !!arg; break;
    case 74: *out = f->nosigpipe; break;
    default: return 22;
    }
    return 0;
}

int bx_files(struct bx_process *p, int nr, const uint64_t *x, uint64_t *out) {
    struct bx_storage *s = p->task->fs;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]);
    struct bx_file *f = get(s, x[0]);
    if (nr == 42) {
        uint32_t ends[2];
        int rc = make_pipe(p->task, ends);
        if (!rc) { *out = ends[0]; p->cpu.x[1] = ends[1]; }
        return rc;
    }
    if (nr == 5 || nr == 10 || nr == 33 || nr == 338 || nr == 340) {
        const char *path = bx_string(p, a, PATH_MAX);
        if (!path) return 14;
        if (nr == 5) return open_file(p, path, b, out);
        struct bx_node *node = lookup(s, path);
        if (nr == 10) {
            if (!node) return 2;
            if (!node->backing->owner) return 13;
            node->unlinked = true;
            if (!node->opens) remove_node(s, node);
            return 0;
        }
        bool dir = !strcmp(path, "/") || !strcmp(path, "/tmp") || !strcmp(path, "/private/tmp");
        if (!dir && !node && import_image(p, path, &node)) return 2;
        if (nr == 33) return (b & 2) && (!node || !node->backing->owner) ? 13 : 0;
        return file_stat(p, node, b, 0040755);
    }
    if (!f) return 9;
    switch (nr) {
    case 3: case 4: case 153: case 154:
        return io(p, f, x, out, nr == 4 || nr == 154, nr >= 153);
    case 6: s->files[a] = NULL; release(p->task, f); return 0;
    case 41: return duplicate(p, f, 3, false, out);
    case 90: return duplicate(p, f, b, true, out);
    case 92: return control(p, f, b, x[2], out);
    case 95: return f->node ? 0 : 22;
    case 199: {
        if (!f->node || x[2] > 2) return 29;
        int64_t base = x[2] == 0 ? 0 : x[2] == 1 ? f->pos : f->node->size, next;
        if (__builtin_add_overflow(base, (int64_t)x[1], &next) || next < 0) return 22;
        *out = f->pos = next;
        return 0;
    }
    case 201: return !f->node || !(f->flags & 3) ? 9 : resize(f->node, x[1]);
    case 339: return file_stat(p, f->node, b, f->pipe ? 0010600 : 0020666);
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

int bx_file_call(struct bx_process *p, enum call nr, uint64_t *out) {
    static const int op[] = {
        [BX_open] = 5, [BX_unlink] = 10, [BX_access] = 33, [BX_stat] = 338, [BX_lstat] = 340,
        [BX_fstat] = 339, [BX_fcntl] = 92, [BX_dup] = 41, [BX_dup2] = 90, [BX_pread] = 153,
        [BX_pwrite] = 154, [BX_lseek] = 199, [BX_ftruncate] = 201, [BX_fsync] = 95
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
    case BX_mkstemp: {
        const char *path = bx_string(p, a, PATH_MAX);
        size_t n = path ? strlen(path) : 0;
        if (n < 6 || strcmp(path + n - 6, "XXXXXX")) return bx_errno(p, out, 22);
        if (!bx_access(p, a + n - 6, 6, BX_W)) return bx_errno(p, out, 14);
        uint8_t random[6];
        if (getrandom(random, 6, 0) != 6) return bx_errno(p, out, 5);
        for (unsigned i = 0; i < 6; ++i)
            p->ram[a + n - 6 + i] = "abcdefghijklmnopqrstuvwxyz0123456789"[random[i] % 36];
        err = open_file(p, path, D_CREAT | D_EXCL | D_RDWR, out);
        break;
    }
    case BX_openat:
        if ((int)x[0] != -2) return bx_errno(p, out, 9);
        err = bx_files(p, 5, x + 1, out);
        break;
    case BX_creat: {
        uint64_t args[] = {a, D_WRITE | D_CREAT | D_TRUNC};
        err = bx_files(p, 5, args, out);
        break;
    }
    case BX_fcntl: {
        uint64_t args[] = {x[0], x[1], 0};
        if (x[1] == 0 || x[1] == 2 || x[1] == 4 || x[1] == 45 || x[1] == 48 ||
            x[1] == 50 || x[1] == 73) {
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
    case BX_isatty: *out = x[0] <= 2 && isatty(x[0]); break;
    default: err = bx_files(p, op[nr], x, out); break;
    }
    return err ? bx_errno(p, out, err) : -1;
}
