// Bounded scanf subset for Darwin's stack-based variadic ABI. Do not pass a
// guest format or guest pointer to host scanf. A lookahead character stays
// available to the next call, including on a pipe with no seek operation.
#define _GNU_SOURCE
#include "storage.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 1 << 20 };
struct input {
    struct bx_process *p;
    int fd;
    const unsigned char *string;
    size_t used;
};
static int peek(struct input *in) {
    if (in->used >= LIMIT) return EOF;
    if (in->string) return in->string[in->used] ? in->string[in->used] : EOF;
    struct bx_stdio *s = in->p->task->fs->streams + in->fd;
    if (!s->saved) {
        int c = bx_stream_get(in->p, in->fd);
        if (c == EOF) return EOF;
        s->saved = c + 1;
    }
    return s->saved - 1;
}
static void take(struct input *in) {
    if (!in->string) in->p->task->fs->streams[in->fd].saved = 0;
    ++in->used;
}
static void spaces(struct input *in) {
    while (isspace(peek(in))) take(in);
}
static int digit(int c) {
    if (isdigit(c)) return c - '0';
    c = tolower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
}
static bool integer(struct input *in, size_t width, char kind, uint64_t *value) {
    size_t end = in->used + width;
    int base = kind == 'o' ? 8 : strchr("xXp", kind) ? 16 : 10;
    bool minus = peek(in) == '-', digits = false;
    if (minus || peek(in) == '+') take(in);
    if (in->used < end && peek(in) == '0') {
        take(in);
        digits = true;
        if (kind == 'i') base = 8;
        if ((kind == 'i' || base == 16) && in->used < end && tolower(peek(in)) == 'x') {
            base = 16;
            take(in);
            digits = false;
        }
    }
    uint64_t n = 0;
    while (in->used < end) {
        int d = digit(peek(in));
        if (d >= base) break;
        digits = true;
        n = n * base + d;
        take(in);
    }
    *value = minus ? 0 - n : n;
    return digits;
}
static bool real(struct input *in, size_t width, uint64_t *value, size_t bytes) {
    char buffer[512];
    if (width > sizeof buffer - 1) width = sizeof buffer - 1;
    bool point = false, exp = false, number = false;
    size_t i = 0;
    while (i < width) {
        int c = peek(in);
        if (isdigit(c)) number = true;
        else if (c == '.' && !point && !exp) point = true;
        else if (tolower(c) == 'e' && number && !exp) { exp = true; number = false; }
        else if ((c != '+' && c != '-') || (i && tolower((unsigned char)buffer[i-1]) != 'e')) break;
        buffer[i++] = c;
        take(in);
    }
    if (!number) return false;
    buffer[i] = 0;
    double d = strtod(buffer, NULL);
    if (bytes == 8) memcpy(value, &d, 8);
    else {
        float f = (float)d;
        memcpy(value, &f, 4);
    }
    return true;
}
static bool scanset(const char **fmt, bool set[256]) {
    const unsigned char *f = (const unsigned char *)*fmt;
    bool invert = *f == '^';
    if (invert) ++f;
    if (*f == ']') set[*f++] = true;
    while (*f && *f != ']') {
        int start = *f++;
        int end = start;
        if (*f == '-' && f[1] && f[1] != ']' && f[1] >= start) {
            end = f[1];
            f += 2;
        }
        for (int c = start; c <= end; ++c) set[c] = true;
    }
    if (*f != ']') return false;
    if (invert) for (int c = 0; c < 256; ++c) set[c] = !set[c];
    *fmt = (const char *)f + 1;
    return true;
}

static int scan(struct input *in, const char *f, uint64_t sp, uint64_t *out) {
    struct bx_process *p = in->p;
    unsigned matched = 0;
    bool exhausted = false;
    while (*f) {
        if (isspace((unsigned char)*f)) {
            spaces(in);
            ++f;
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') ++f;
            int c = peek(in);
            if (c != (unsigned char)*f++) { exhausted = c == EOF; break; }
            take(in);
            continue;
        }
        ++f;
        bool suppress = *f == '*';
        if (suppress) ++f;
        size_t width = 0, bytes = 4;
        while (isdigit((unsigned char)*f)) {
            width = width * 10 + *f++ - '0';
            if (width > LIMIT) return bx_errno(p, out, 22);
        }
        if (*f == 'h') { ++f; bytes = 2; if (*f == 'h') { ++f; bytes = 1; } }
        else if (*f == 'l') { ++f; bytes = 8; if (*f == 'l') ++f; }
        else if (*f && strchr("jztL", *f)) { ++f; bytes = 8; }
        if (!*f) return bx_errno(p, out, 22);
        char kind = *f++;
        if (!width) width = kind == 'c' ? 1 : LIMIT;
        if (!strchr("cn[", kind)) spaces(in);
        if (kind != 'n' && peek(in) == EOF) { exhausted = true; break; }
        uint64_t dst = 0, value = in->used;
        if (!suppress) {
            if (!bx_access(p, sp, 8, BX_R)) return bx_library_fault(p, sp);
            memcpy(&dst, p->ram + sp, 8);
            dst = bx_strip(dst);
            sp += 8;
        }
        if (strchr("cs[", kind)) {
            bool set[256] = {0};
            if (bytes != 4 || (kind == '[' && !scanset(&f, set))) return bx_errno(p, out, 22);
            size_t n = 0;
            while (n < width) {
                int c = peek(in);
                if (c == EOF || (kind == 's' && isspace(c)) || (kind == '[' && !set[c])) break;
                if (!suppress) {
                    if (!bx_access(p, dst + n, 1, BX_W)) return bx_library_fault(p, dst + n);
                    p->ram[dst + n] = c;
                }
                ++n;
                take(in);
            }
            if (!n) break;
            if (!suppress && kind != 'c') {
                if (!bx_access(p, dst + n, 1, BX_W)) return bx_library_fault(p, dst + n);
                p->ram[dst + n] = 0;
            }
        } else {
            if (strchr("iudopxX", kind)) {
                if (kind == 'p') bytes = 8;
                if (!integer(in, width, kind, &value)) break;
            } else if (strchr("eEfgFG", kind)) {
                if (bytes < 4 || !real(in, width, &value, bytes)) break;
            } else if (kind != 'n') return bx_errno(p, out, 22);
            if (!suppress) {
                if (!bx_access(p, dst, bytes, BX_W)) return bx_library_fault(p, dst);
                memcpy(p->ram + dst, &value, bytes);
            }
        }
        if (!suppress && kind != 'n') ++matched;
    }
    *out = exhausted && !matched ? UINT64_MAX : matched;
    return -1;
}

int bx_scan(struct bx_process *p, enum call nr, uint64_t *out) {
    struct input in = {.p = p};
    if (nr == BX_sscanf) {
        in.string = (const unsigned char *)bx_string(p, p->cpu.x[0], LIMIT);
        if (!in.string) return bx_library_fault(p, p->cpu.x[0]);
    } else if (nr == BX_fscanf) {
        in.fd = bx_stream(p, p->cpu.x[0]);
        if (in.fd < 0) return bx_errno(p, out, 9);
    }
    uint64_t addr = p->cpu.x[nr != BX_scanf];
    const char *s = bx_string(p, addr, 65536);
    if (!s) return bx_library_fault(p, addr);
    // Blocking stream input can yield to other guest threads.
    char *format = strdup(s);
    if (!format) return bx_errno(p, out, 12);
    int rc = scan(&in, format, p->cpu.sp, out);
    free(format);
    return rc;
}
