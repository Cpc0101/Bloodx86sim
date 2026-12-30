// Darwin FILE pointers are opaque guest handles. Keep stream flags in the
// task and route every non-standard descriptor through its virtual files.
#include "storage.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

enum { INPUT = 1, OUTPUT = 2, HANDLES = 8192, BUFFER = 12288, BUFFER_SIZE = 4096 };
_Static_assert(HANDLES + 16 * BX_FDS <= BX_DARWIN_PAGE, "stdio handle range");
_Static_assert(BUFFER + BUFFER_SIZE <= BX_DARWIN_PAGE, "thread I/O scratch");

static uint64_t handle(const struct bx_process *p, int fd) {
    uint64_t data = p->gateway + BX_DARWIN_PAGE;
    if (fd < 3) return data + (fd ? 8 * fd : 32);
    return data + HANDLES + 16 * fd;
}
int bx_stream(const struct bx_process *p, uint64_t ptr) {
    ptr = bx_strip(ptr);
    for (int fd = 0; fd <= 2; ++fd)
        if (ptr == handle(p, fd)) return !p->task->fs->files[fd] ? -2 : fd;
    uint64_t offset = ptr - handle(p, 3);
    if (offset % 16 || offset / 16 >= BX_FDS - 3) return -2;
    int fd = 3 + offset / 16;
    return p->task->fs->streams[fd].mode ? fd : -2;
}

static int error(struct bx_process *p, int fd, int code) {
    uint64_t ignored;
    if (fd >= 0) p->task->fs->streams[fd].error = true;
    bx_errno(p, &ignored, code);
    return code;
}

static int stream_open(struct bx_process *p, bool by_fd, uint64_t *out) {
    const uint64_t *x = p->cpu.x;
    const char *mode = bx_string(p, x[1], 32);
    if (!mode || !*mode || !strchr("rwa", *mode)) return 22;
    bool plus = strchr(mode, '+') != NULL;
    unsigned flags = plus ? 2 : *mode == 'r' ? 0 : 1;
    if (*mode != 'r') flags |= 0x200 | (*mode == 'a' ? 8 : 0x400);
    for (const char *c = mode + 1; *c; ++c) {
        if (*c == 'e') flags |= 0x1000000;
        else if (*c == 'x' && *mode == 'w') flags |= 0x800;
        else if (*c != '+' && *c != 'b') return 22;
    }
    unsigned access = plus ? INPUT | OUTPUT : *mode == 'r' ? INPUT : OUTPUT;
    uint64_t fd = x[0];
    if (by_fd) {
        if (fd >= BX_FDS) return 9;
        uint64_t args[] = {fd, 3, 0}, old = 0;
        int rc = bx_files(p, 92, args, &old);
        if (rc) return rc;
        if (((access & INPUT) && (old & 3) == 1) || ((access & OUTPUT) && !(old & 3))) return 22;
        if (flags & 8) {
            args[1] = 4;
            args[2] = old | 8;
            if ((rc = bx_files(p, 92, args, &old))) return rc;
        }
        if (flags & 0x1000000) p->task->fs->cloexec[fd] = true;
    } else {
        uint64_t args[] = {x[0], flags, 0666};
        int rc = bx_files(p, 5, args, &fd);
        if (rc) return rc;
        if (*mode == 'a' && !plus) {
            uint64_t seek[] = {fd, 0, 2}, ignored;
            bx_files(p, 199, seek, &ignored);
        }
    }
    p->task->fs->streams[fd] = (struct bx_stdio){.mode = access};
    *out = handle(p, fd);
    return 0;
}

static int read_bytes(struct bx_process *p, int fd, uint64_t dst, size_t count, uint64_t *used) {
    *used = 0;
    if (fd < 0) return error(p, fd, 9);
    struct bx_stdio *s = &p->task->fs->streams[fd];
    if (s->mode ? !(s->mode & INPUT) : fd != 0) return error(p, fd, 9);
    if (!bx_access(p, dst, count, BX_W)) return error(p, fd, 14);
    if (count && s->saved) {
        p->ram[dst] = s->saved - 1;
        s->saved = 0;
        ++*used;
    }
    while (*used < count && !s->eof) {
        uint64_t args[] = {fd, dst + *used, count - *used}, n = 0;
        int rc = bx_bsd(p, 3, args, &n);
        if (rc) return error(p, fd, rc);
        if (!n) s->eof = true;
        *used += n;
    }
    return 0;
}

int bx_stream_get(struct bx_process *p, int fd) {
    uint64_t addr = p->tls + BUFFER, n;
    if (read_bytes(p, fd, addr, 1, &n) || !n) return EOF;
    return p->ram[addr];
}

int bx_stream_write(struct bx_process *p, int fd, const void *src, size_t count, uint64_t *used) {
    *used = 0;
    if (fd < 0) return error(p, fd, 9);
    unsigned mode = p->task->fs->streams[fd].mode;
    if (mode ? !(mode & OUTPUT) : (fd != 1 && fd != 2)) return error(p, fd, 9);
    uint64_t scratch = p->tls + BUFFER;
    uintptr_t offset = (uintptr_t)src - (uintptr_t)p->ram;
    bool guest = offset < p->size;
    while (*used < count) {
        size_t len = count - *used;
        // A blocked write may release the task gate. Only keep private
        // formatting buffers across it. Guest strings go through bx_bsd
        // directly so each remaining span is validated again on resume.
        if (!guest) {
            if (len > BUFFER_SIZE) len = BUFFER_SIZE;
            if (!bx_access(p, scratch, len, BX_W)) return error(p, fd, 14);
            memmove(p->ram + scratch, (const char *)src + *used, len);
        }
        uint64_t args[] = {fd, guest ? offset + *used : scratch, len}, n = 0;
        int rc = bx_bsd(p, 4, args, &n);
        if (rc || !n) return error(p, fd, rc ? rc : 5);
        *used += n;
    }
    return 0;
}

static int position(struct bx_process *p, int fd, enum call nr, uint64_t *out) {
    struct bx_stdio *s = p->task->fs->streams + fd;
    bool tell = nr == BX_ftell || nr == BX_ftello;
    uint64_t args[] = {fd, 0, tell}, at = 0;
    if (!tell && nr != BX_rewind) {
        args[1] = p->cpu.x[1];
        args[2] = (uint32_t)p->cpu.x[2];
        if (s->saved && args[2] == 1) {
            if (args[1] == (uint64_t)INT64_MIN) return bx_errno(p, out, 22);
            --args[1];
        }
    }
    int rc = bx_files(p, 199, args, &at);
    if (rc) return bx_errno(p, out, rc);
    if (tell) *out = at - (s->saved && at);
    else {
        s->saved = 0;
        s->eof = false;
        if (nr == BX_rewind) s->error = false;
    }
    return -1;
}

int bx_stream_call(struct bx_process *p, enum call nr, uint64_t *out) {
    const uint64_t *x = p->cpu.x;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]);
    int fd;
    switch (nr) {
    case BX_fopen: case BX_fdopen: {
        int rc = stream_open(p, nr == BX_fdopen, out);
        if (rc) { bx_errno(p, out, rc); *out = 0; }
        return -1;
    }
    case BX_sscanf: case BX_fscanf: case BX_scanf: return bx_scan(p, nr, out);
    case FFLUSH:
        if (!a) {
            if (fflush(stdout) || fflush(stderr)) return bx_errno(p, out, 5);
            return -1;
        }
        fd = bx_stream(p, a);
        break;
    case PRINTF: case PUTS: case PUTCHAR: fd = 1; break;
    case BX_getchar: fd = 0; break;
    case BX_fgets: fd = bx_stream(p, x[2]); break;
    case BX_fputs: case BX_fputc: case BX_putc: case BX_ungetc: fd = bx_stream(p, b); break;
    case BX_fread: case FWRITE: fd = bx_stream(p, x[3]); break;
    default: fd = bx_stream(p, a); break;
    }
    if (fd < 0 || (fd < 3 && !p->task->fs->files[fd])) {
        bx_errno(p, out, 9);
        if (nr == BX_fread || nr == FWRITE || nr == BX_fgets) *out = 0;
        return -1;
    }
    struct bx_stdio *s = p->task->fs->streams + fd;
    uint64_t n = 0;
    switch (nr) {
    case BX_fclose: {
        if (fd == 1 || fd == 2) fflush(fd == 1 ? stdout : stderr);
        uint64_t args[] = {fd};
        int rc = bx_bsd(p, 6, args, out);
        if (rc) return bx_errno(p, out, rc);
        *s = (struct bx_stdio){0};
        break;
    }
    case BX_fileno: *out = fd; break;
    case BX_setbuf: case BX_setvbuf: {
        int mode = nr == BX_setbuf ? (b ? 0 : 2) : (int)x[2];
        if (mode < 0 || mode > 2) return bx_errno(p, out, 22);
        // Streams are unbuffered, including redirected stdout and stderr.
        break;
    }
    case FFLUSH:
        if ((fd == 1 || fd == 2) && fflush(fd == 1 ? stdout : stderr)) return bx_errno(p, out, 5);
        break;
    case BX_ferror: *out = s->error; break;
    case BX_feof: *out = s->eof; break;
    case BX_clearerr: s->error = s->eof = false; break;
    case BX_ftell: case BX_ftello: case BX_fseek: case BX_fseeko: case BX_rewind:
        return position(p, fd, nr, out);
    case PRINTF: case FPRINTF: {
        int rc = bx_format(p, fd, nr == PRINTF ? a : b, 0, 0);
        if (rc == -2) *out = UINT64_MAX;
        else if (rc < 0) return 139;
        else *out = rc;
        break;
    }
    case BX_getc: case BX_fgetc: case BX_getchar:
        *out = (uint32_t)bx_stream_get(p, fd);
        break;
    case BX_ungetc:
        if ((int)x[0] == EOF || s->saved || (fd && !(s->mode & INPUT))) *out = UINT64_MAX;
        else {
            s->saved = (uint8_t)x[0] + 1;
            s->eof = false;
            *out = (uint8_t)x[0];
        }
        break;
    case BX_fgets: {
        int len = (int)x[1];
        if (len <= 0) { bx_errno(p, out, 22); *out = 0; break; }
        if (!bx_access(p, a, len, BX_W)) return bx_library_fault(p, a);
        for (int i = 0; i < len - 1; ++i) {
            int c = bx_stream_get(p, fd);
            if (c == EOF) break;
            if (!bx_access(p, a + n, 1, BX_W)) return bx_library_fault(p, a + n);
            p->ram[a + n++] = (uint8_t)c;
            if (c == '\n') break;
        }
        if (!n && len > 1) { *out = 0; break; }
        if (!bx_access(p, a + n, 1, BX_W)) return bx_library_fault(p, a + n);
        p->ram[a + n] = 0;
        *out = x[0];
        break;
    }
    case BX_fread: case FWRITE: {
        size_t size = x[1], count = x[2];
        if (!size || !count) break;
        if (count > SIZE_MAX / size) { error(p, fd, 84); break; }
        size_t len = size * count;
        if (nr == BX_fread) read_bytes(p, fd, a, len, &n);
        else if (!bx_access(p, a, len, BX_R)) return bx_library_fault(p, a);
        else bx_stream_write(p, fd, p->ram + a, len, &n);
        *out = n / size;
        break;
    }
    case PUTS: case BX_fputs: {
        const char *str = bx_string(p, a, SIZE_MAX);
        if (!str) return bx_library_fault(p, a);
        if (bx_stream_write(p, fd, str, strlen(str), &n) ||
            (nr == PUTS && bx_stream_write(p, fd, "\n", 1, &n))) *out = UINT64_MAX;
        break;
    }
    case PUTCHAR: case BX_fputc: case BX_putc: {
        unsigned char ch = x[0];
        *out = bx_stream_write(p, fd, &ch, 1, &n) ? UINT64_MAX : ch;
        break;
    }
    default: return 132;
    }
    return -1;
}
