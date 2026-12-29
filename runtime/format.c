#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Apple AArch64 passes unnamed scalar arguments in eight-byte stack slots.
// Build one validated conversion at a time. Guest strings, guest pointers,
// lengths and writes are checked before crossing the host stdio boundary.
enum { MAX_TEXT = 1 << 20, MAX_FIELD = 4096 };

const char *bx_string(struct bx_process *p, uint64_t address, size_t limit) {
    uint64_t first = bx_strip(address), pos = first;
    if (limit > MAX_TEXT) limit = MAX_TEXT;
    while (pos - first < limit) {
        size_t n = BX_PAGE - (pos & (BX_PAGE - 1));
        if (n > limit - (pos - first)) n = limit - (pos - first);
        if (!bx_access(p, pos, n, BX_R)) return NULL;
        if (memchr(p->ram + pos, 0, n)) return (char *)p->ram + first;
        pos += n;
    }
    return NULL;
}

static bool pop_arg(struct bx_process *p, uint64_t *sp, uint64_t *arg) {
    if (!bx_access(p, *sp, 8, BX_R)) return false;
    memcpy(arg, p->ram + *sp, 8);
    *sp += 8;
    return true;
}

static int field(struct bx_process *p, const char **fmt, uint64_t *sp) {
    if (**fmt == '*') {
        uint64_t value;
        ++*fmt;
        if (!pop_arg(p, sp, &value) || (uint32_t)value > MAX_FIELD) return -1;
        return (int)(uint32_t)value;
    }
    int value = 0;
    while (isdigit((unsigned char)**fmt)) {
        value = value * 10 + *(*fmt)++ - '0';
        if (value > MAX_FIELD) return -1;
    }
    return value;
}

static int conversion(struct bx_process *p, const char **fmt, uint64_t *sp,
                      char *out, size_t cap) {
    const char *f = *fmt;
    char spec[48] = "%";
    size_t n = 1;
    while (*f && strchr("#0- +", *f)) {
        if (n > 8) return -1;
        spec[n++] = *f++;
    }
    if (*f == '*' || isdigit((unsigned char)*f)) {
        int width = field(p, &f, sp);
        if (width < 0) return -1;
        n += snprintf(spec + n, sizeof spec - n, "%d", width);
    }
    int precision = -1;
    if (*f == '.') {
        ++f;
        precision = field(p, &f, sp);
        if (precision < 0) return -1;
        n += snprintf(spec + n, sizeof spec - n, ".%d", precision);
    }
    int bits = 32;
    if (*f == 'l' || *f == 'z' || *f == 'j' || *f == 't') {
        bits = 64;
        if (*f++ == 'l' && *f == 'l') ++f;
    } else if (*f == 'h') {
        bits = 16;
        if (*++f == 'h') { ++f; bits = 8; }
    }
    if (!*f) return -1;
    char kind = *f++;
    *fmt = f;
    uint64_t value;
    if (!pop_arg(p, sp, &value)) return -1;
    if (strchr("diuoxX", kind)) {
        spec[n++] = 'l';
        spec[n++] = 'l';
        spec[n++] = kind;
        spec[n] = 0;
        if (kind == 'd' || kind == 'i') {
            int64_t signed_value = (int64_t)value;
            if (bits == 32) signed_value = (int32_t)value;
            if (bits == 16) signed_value = (int16_t)value;
            if (bits == 8) signed_value = (int8_t)value;
            return snprintf(out, cap, spec, (long long)signed_value);
        }
        return snprintf(out, cap, spec, (unsigned long long)(value & (UINT64_MAX >> (64 - bits))));
    }
    spec[n++] = kind;
    spec[n] = 0;
    if (kind == 'c') return snprintf(out, cap, spec, (int)value);
    if (kind == 'p') return snprintf(out, cap, "0x%llx", (unsigned long long)value);
    if (kind == 's') {
        const char *str = value ? bx_string(p, value, MAX_TEXT) : "(null)";
        if (!str && precision > 0 && bx_access(p, bx_strip(value), precision, BX_R))
            str = (const char *)p->ram + bx_strip(value);
        if (!precision) str = "";
        return str ? snprintf(out, cap, spec, str) : -1;
    }
    if (strchr("aAeEfFgG", kind)) {
        double v;
        memcpy(&v, &value, sizeof v);
        return snprintf(out, cap, spec, v);
    }
    return -1;
}

// stream == -1 selects snprintf. Its returned count excludes the NUL
// terminator and is independent of output truncation.
int bx_format(struct bx_process *p, int stream, uint64_t format, uint64_t dst, uint64_t cap) {
    return bx_format_args(p, stream, format, dst, cap, p->cpu.sp);
}

int bx_format_args(struct bx_process *p, int stream, uint64_t format, uint64_t dst,
                   uint64_t cap, uint64_t sp) {
    const char *f = bx_string(p, format, MAX_TEXT);
    if (!f) return -1;
    char *out = malloc(MAX_TEXT + 1);
    if (!out) return -1;
    size_t used = 0;
    int rc = -1;
    while (*f) {
        if (used >= MAX_TEXT) goto done;
        if (*f != '%') { out[used++] = *f++; continue; }
        ++f;
        if (*f == '%') { out[used++] = *f++; continue; }
        int count = conversion(p, &f, &sp, out + used, MAX_TEXT + 1 - used);
        if (count < 0 || (size_t)count > MAX_TEXT - used) goto done;
        used += count;
    }
    if (stream == -1) {
        if (cap) {
            size_t n = used < cap ? used : cap - 1;
            dst = bx_strip(dst);
            if (!bx_access(p, dst, n + 1, BX_W)) goto done;
            memcpy(p->ram + dst, out, n);
            p->ram[dst + n] = 0;
        }
    } else {
        if (stream != 1 && stream != 2) goto done;
        if (p->task->closed_stdio & (1u << stream)) goto done;
        FILE *file = stream == 1 ? stdout : stderr;
        if (fwrite(out, 1, used, file) != used) goto done;
        if (p->task->flush_stdio & (1u << stream)) fflush(file);
    }
    rc = (int)used;
done:
    free(out);
    return rc;
}
