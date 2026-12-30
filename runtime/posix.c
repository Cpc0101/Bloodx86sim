#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

// Translate only the common errno values whose meanings we implement.
static const char *message(unsigned err) {
    switch (err) {
    case 0: return "Undefined error: 0";
    case 1: return "Operation not permitted";
    case 2: return "No such file or directory";
    case 3: return "No such process";
    case 4: return "Interrupted system call";
    case 5: return "Input/output error";
    case 9: return "Bad file descriptor";
    case 11: return "Resource deadlock avoided";
    case 12: return "Cannot allocate memory";
    case 13: return "Permission denied";
    case 14: return "Bad address";
    case 16: return "Resource busy";
    case 17: return "File exists";
    case 22: return "Invalid argument";
    case 28: return "No space left on device";
    case 32: return "Broken pipe";
    case 34: return "Result too large";
    case 35: return "Resource temporarily unavailable";
    case 38: return "Socket operation on non-socket";
    case 39: return "Destination address required";
    case 40: return "Message too long";
    case 42: return "Protocol not available";
    case 43: return "Protocol not supported";
    case 44: return "Socket type not supported";
    case 45: return "Operation not supported";
    case 47: return "Address family not supported by protocol family";
    case 48: return "Address already in use";
    case 49: return "Can't assign requested address";
    case 51: return "Network is unreachable";
    case 55: return "No buffer space available";
    case 56: return "Socket is already connected";
    case 57: return "Socket is not connected";
    case 61: return "Connection refused";
    case 60: return "Operation timed out";
    case 78: return "Function not implemented";
    default: return "Unknown error";
    }
}

int bx_errno(struct bx_process *p, uint64_t *out, int err) {
    memcpy(p->ram + p->tls + 128, &err, 4);
    *out = UINT64_MAX;
    return -1;
}

// strn* operations may stop before the end of a mapped page. Never scan
// an unmapped neighbour just to emulate a bounded comparison or copy.
static bool length(struct bx_process *p, uint64_t addr, uint64_t n, size_t *out) {
    size_t used = 0;
    while (used < n) {
        size_t count = BX_PAGE - ((addr + used) & (BX_PAGE - 1));
        if (count > n - used) count = n - used;
        if (!bx_access(p, addr + used, count, BX_R)) return false;
        uint8_t *s = p->ram + addr + used;
        uint8_t *end = memchr(s, 0, count);
        if (end) { *out = used + (size_t)(end - s); return true; }
        used += count;
    }
    *out = used;
    return true;
}

static int copy_string(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, dst = bx_strip(x[0]), src = bx_strip(x[1]), n = x[2];
    bool cat = nr == BX_strcat || nr == BX_strncat || nr == BX_strlcat ||
               nr == BX___strcat_chk || nr == BX___strncat_chk || nr == BX___strlcat_chk;
    bool trunc = nr == BX_strlcpy || nr == BX_strlcat ||
                 nr == BX___strlcpy_chk || nr == BX___strlcat_chk;
    bool bounded = nr == BX_strncpy || nr == BX_strncat ||
                   nr == BX___strncpy_chk || nr == BX___strncat_chk;
    uint64_t cap = nr >= BX___strcpy_chk ? (trunc || bounded ? x[3] : n) : UINT64_MAX;
    if (trunc && n > cap) return 134;
    size_t have = 0, need = 0;
    if (!length(p, src, bounded ? n : SIZE_MAX, &need)) return 139;
    if (cat && !length(p, dst, trunc ? n : SIZE_MAX, &have)) return 139;
    *out = trunc ? have + need : x[0];
    if (trunc && n <= have) return -1;
    size_t bytes = bounded && !cat ? n : need + 1;
    if (trunc && bytes > n - have) bytes = n - have;
    if (have > cap || bytes > cap - have) return 134;
    if (!bytes) return -1;
    if (!bx_access(p, dst + have, bytes, BX_W)) return 139;
    size_t written = need < bytes ? need : trunc ? bytes - 1 : bytes;
    if (written) memmove(p->ram + dst + have, p->ram + src, written);
    if (bytes > written) memset(p->ram + dst + have + written, 0, bytes - written);
    return -1;
}

static int number(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]), b = bx_strip(x[1]);
    const char *s = bx_string(p, a, SIZE_MAX);
    if (!s) return 139;
    bool simple = nr == BX_atol || nr == BX_atoll;
    if (simple) b = 0;
    if (b && !bx_access(p, b, 8, BX_W)) return 139;
    char *tail = (char *)s;
    int radix = simple ? 10 : (int)x[2], err = 0;
    errno = 0;
    if (nr == BX_strtod || nr == BX_strtof) {
        p->cpu.v_lo[0] = p->cpu.v_hi[0] = 0;
        if (nr == BX_strtod) {
            double value = strtod(s, &tail);
            memcpy(p->cpu.v_lo, &value, 8);
        } else {
            float value = strtof(s, &tail);
            memcpy(p->cpu.v_lo, &value, 4);
        }
    } else if (radix && (radix < 2 || radix > 36)) err = 22;
    else if (nr == BX_strtoul || nr == BX_strtoull) *out = strtoull(s, &tail, radix);
    else *out = strtoll(s, &tail, radix);
    if (errno == ERANGE) err = 34;
    if (err) memcpy(p->ram + p->tls + 128, &err, 4);
    if (b) {
        uint64_t end = x[0] + (uint64_t)(tail - s);
        memcpy(p->ram + b, &end, 8);
    }
    return -1;
}

static int random_bytes(void *dst, size_t size) {
    size_t done = 0;
    while (done < size) {
        ssize_t n = getrandom((char *)dst + done, size - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        done += n;
    }
    return 0;
}

static int format(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, dst = bx_strip(x[0]), cap = SIZE_MAX, args = p->cpu.sp, fmt = x[1];
    int stream = -1;
    switch (nr) {
    case BX_vsnprintf: cap = x[1]; fmt = x[2]; args = x[3]; break;
    case BX_vsprintf: args = x[2]; break;
    case BX_vprintf: stream = 1; fmt = x[0]; args = x[1]; break;
    case BX_vfprintf: stream = bx_stream(p, x[0]); args = x[2]; break;
    case BX___snprintf_chk:
        if (x[1] > x[3]) return 134;
        cap = x[1]; fmt = x[4]; break;
    case BX___sprintf_chk: cap = x[2]; fmt = x[3]; break;
    default: break;
    }
    if (nr == BX_vfprintf && stream < 0) return bx_errno(p, out, 9);
    int n = bx_format_args(p, stream, fmt, dst, cap, bx_strip(args));
    if (n == -2) { *out = UINT64_MAX; return -1; }
    if (n < 0) return 139;
    if (nr == BX___sprintf_chk && (uint64_t)n >= cap) return 134;
    *out = n;
    return -1;
}

int bx_posix_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]), b = bx_strip(x[1]), n = x[2];
    const char *s, *t, *ptr = NULL;
    size_t len, len2;
    if (nr <= BX_strtof) return number(p, nr, out);
    if (nr >= BX_strcpy && nr <= BX___strlcat_chk) return copy_string(p, nr, out);
    if (nr >= BX_sprintf && nr <= BX___sprintf_chk) return format(p, nr, out);
    switch (nr) {
    case BX_strncmp: case BX_strncasecmp:
        if (!n) break;
        if (!length(p, a, n, &len) || !length(p, b, n, &len2)) return 139;
        s = (char *)p->ram + a; t = (char *)p->ram + b;
        *out = (uint32_t)(nr == BX_strncmp ? strncmp(s, t, n) : strncasecmp(s, t, n));
        break;
    case BX_strchr: case BX_strrchr: case BX_strstr: case BX_strspn: case BX_strcspn:
    case BX_strpbrk: case BX_strcasecmp:
        s = bx_string(p, a, SIZE_MAX);
        if (!s) return 139;
        if (nr == BX_strchr) ptr = strchr(s, (int)x[1]);
        else if (nr == BX_strrchr) ptr = strrchr(s, (int)x[1]);
        else {
            t = bx_string(p, b, SIZE_MAX);
            if (!t) return 139;
            if (nr == BX_strstr) ptr = strstr(s, t);
            else if (nr == BX_strpbrk) ptr = strpbrk(s, t);
            else if (nr == BX_strspn) *out = strspn(s, t);
            else if (nr == BX_strcspn) *out = strcspn(s, t);
            else *out = (uint32_t)strcasecmp(s, t);
        }
        if (ptr) *out = x[0] + (ptr - s);
        break;
    case BX_strdup: case BX_strndup: case BX_strnlen:
        if (!length(p, a, nr == BX_strdup ? SIZE_MAX : x[1], &len)) return 139;
        if (nr == BX_strnlen) { *out = len; break; }
        *out = bx_alloc(p, len + 1, 16);
        if (*out) {
            if (len) memmove(p->ram + *out, p->ram + a, len);
            p->ram[*out + len] = 0;
        }
        break;
    case BX_memchr:
        if (!n) break;
        if (!bx_access(p, a, n, BX_R)) return 139;
        ptr = memchr(p->ram + a, (int)x[1], n);
        if (ptr) *out = x[0] + (ptr - (char *)p->ram - a);
        break;
    case BX_bcmp: case BX_bcopy:
        if (!n) break;
        if (!bx_access(p, a, n, BX_R) || !bx_access(p, b, n, nr == BX_bcmp ? BX_R : BX_W)) return 139;
        if (nr == BX_bcmp) *out = (uint32_t)memcmp(p->ram + a, p->ram + b, n);
        else memmove(p->ram + b, p->ram + a, n);
        break;
    case BX___memmove_chk: case BX___memset_chk:
        if (n > x[3]) return 134;
        if (!bx_access(p, a, n, BX_W) || (nr == BX___memmove_chk && !bx_access(p, b, n, BX_R)))
            return 139;
        if (n && nr == BX___memmove_chk) memmove(p->ram + a, p->ram + b, n);
        else if (n) memset(p->ram + a, x[1], n);
        *out = x[0];
        break;
    case BX_memset_pattern4: case BX_memset_pattern8: case BX_memset_pattern16: {
        size_t width = nr == BX_memset_pattern4 ? 4 : nr == BX_memset_pattern8 ? 8 : 16;
        if (!n) break;
        if (!bx_access(p, b, width, BX_R) || !bx_access(p, a, n, BX_W)) return 139;
        // The input can be inside the output. Seed a complete pattern
        // before doubling, leaving only the final copy potentially short.
        size_t filled = n < width ? n : width;
        memmove(p->ram + a, p->ram + b, filled);
        while (filled < n) {
            size_t take = n - filled < filled ? n - filled : filled;
            memcpy(p->ram + a + filled, p->ram + a, take);
            filled += take;
        }
        break;
    }
    case BX_perror: {
        int err;
        memcpy(&err, p->ram + p->tls + 128, 4);
        s = a ? bx_string(p, a, SIZE_MAX) : "";
        if (!s) return 139;
        uint64_t sent;
        if (*s) {
            bx_stream_write(p, 2, s, strlen(s), &sent);
            bx_stream_write(p, 2, ": ", 2, &sent);
        }
        const char *what = message(err);
        bx_stream_write(p, 2, what, strlen(what), &sent);
        bx_stream_write(p, 2, "\n", 1, &sent);
        break;
    }
    case BX_strerror: case BX_strerror_r:
        s = message(a);
        len = strlen(s) + 1;
        if (nr == BX_strerror) { b = *out = p->tls + 9216; n = 128; }
        if (n < len) { *out = 34; break; }
        if (!bx_access(p, b, len, BX_W)) return 139;
        memcpy(p->ram + b, s, len);
        break;
    case BX_abs: case BX_labs: case BX_llabs:
        if (nr == BX_abs) *out = (uint32_t)((int32_t)x[0] < 0 ? -x[0] : x[0]);
        else *out = (int64_t)x[0] < 0 ? -x[0] : x[0];
        break;
    case BX_arc4random: case BX_arc4random_uniform: {
        uint32_t bound = nr == BX_arc4random_uniform ? x[0] : 0, u;
        if (!bound && nr == BX_arc4random_uniform) break;
        do { if (random_bytes(&u, 4)) return 126; } while (bound && u < -bound % bound);
        *out = bound ? u % bound : u;
        break;
    }
    case BX_arc4random_buf: case BX_getentropy:
        if (nr == BX_getentropy && x[1] > 256) return bx_errno(p, out, 5);
        if (!bx_access(p, a, x[1], BX_W)) return bx_errno(p, out, 14);
        if (x[1] && random_bytes(p->ram + a, x[1])) return bx_errno(p, out, 5);
        break;
    case BX_rand_r: {
        unsigned seed;
        if (!bx_access(p, a, 4, BX_R | BX_W)) return 139;
        memcpy(&seed, p->ram + a, 4);
        *out = rand_r(&seed);
        memcpy(p->ram + a, &seed, 4);
        break;
    }
    case BX_aligned_alloc:
        if (!x[0] || x[1] % x[0] || (x[0] & (x[0] - 1))) {
            int err = 22;
            memcpy(p->ram + p->tls + 128, &err, 4);
        } else *out = bx_alloc(p, x[1], x[0]);
        break;
    case BX_valloc: *out = bx_alloc(p, x[0], BX_DARWIN_PAGE); break;
    case BX_malloc_good_size: *out = x[0] > BX_HEAP ? 0 : x[0] ? (x[0] + 15) & ~15ull : 16; break;
    case BX_malloc_default_zone: *out = p->gateway + BX_DARWIN_PAGE + 256; break;
    case BX_malloc_zone_malloc: case BX_malloc_zone_calloc: case BX_malloc_zone_free: case BX_malloc_zone_size:
        if (a != p->gateway + BX_DARWIN_PAGE + 256) return 134;
        x[0] = x[1]; x[1] = n;
        return bx_libc_call(p, nr == BX_malloc_zone_malloc ? BX_malloc :
                            nr == BX_malloc_zone_calloc ? BX_calloc :
                            nr == BX_malloc_zone_free ? BX_free : BX_malloc_size, out);
    case BX_abort: return bx_abort_signal(p, out);
    default: return 132;
    }
    return -1;
}
