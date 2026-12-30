#define _GNU_SOURCE
#include "loader.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int copyout(struct bx_process *p, uint64_t dst, uint64_t len, const void *data, size_t size) {
    if (!bx_access(p, len, 8, BX_R | BX_W)) return 14;
    uint64_t n;
    memcpy(&n, p->ram + len, 8);
    bool short_buf = dst && n < size;
    if (short_buf) size = n;
    if (dst && !bx_access(p, dst, size, BX_W)) return 14;
    if (dst && size) memcpy(p->ram + dst, data, size);
    memcpy(p->ram + len, &size, 8);
    return short_buf ? 12 : 0;
}

static const char *sysctl_name(uint32_t group, uint32_t field) {
    if (group == 6) {
        switch (field) {
        case 1: return "hw.machine";
        case 2: return "hw.model";
        case 3: return "hw.ncpu";
        case 4: return "hw.byteorder";
        case 7: return "hw.pagesize";
        case 16: return "hw.cachelinesize";
        case 24: return "hw.memsize";
        case 25: return "hw.activecpu";
        }
    }
    if (group == 1) {
        if (field == 1) return "kern.ostype";
        if (field == 2) return "kern.osrelease";
        if (field == 10) return "kern.hostname";
        if (field == 14) return "kern.proc";
        if (field == 65) return "kern.osversion";
    }
    return NULL;
}

static int query(struct bx_process *p, const char *key, uint64_t dst, uint64_t len) {
    if (!key) return 2;
    const char *str = NULL;
    uint64_t value = 0;
    size_t width = 4;
    if (!strcmp(key, "hw.machine") || !strcmp(key, "hw.target")) str = "arm64";
    else if (!strcmp(key, "hw.model") || !strcmp(key, "hw.product"))
        str = p->loader->model ? p->loader->model : "arm64";
    else if (!strcmp(key, "kern.ostype")) str = "Darwin";
    else if (!strcmp(key, "kern.hostname")) str = "localhost";
    else if (!strcmp(key, "kern.osversion") && p->loader->build) str = p->loader->build;
    else if (!strcmp(key, "hw.optional.arm64") || !strcmp(key, "hw.optional.neon") ||
             !strcmp(key, "hw.optional.floatingpoint") || !strcmp(key, "hw.cpu64bit_capable")) value = 1;
    else if (!strcmp(key, "hw.cputype")) value = 0x0100000c;
    else if (!strcmp(key, "hw.cpusubtype")) value = 0;
    else if (!strcmp(key, "hw.byteorder")) value = 1234;
    else if (!strcmp(key, "hw.pagesize")) value = BX_DARWIN_PAGE;
    else if (!strcmp(key, "hw.cachelinesize")) { value = 64; width = 8; }
    else if (!strcmp(key, "hw.ncpu") || !strcmp(key, "hw.activecpu") || !strcmp(key, "hw.logicalcpu") ||
             !strcmp(key, "hw.logicalcpu_max") || !strcmp(key, "hw.physicalcpu") ||
             !strcmp(key, "hw.physicalcpu_max")) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        value = cpus > 0 ? cpus : 1;
    } else if (!strcmp(key, "hw.memsize")) {
        long pages = sysconf(_SC_PHYS_PAGES), bytes = sysconf(_SC_PAGESIZE);
        if (pages <= 0 || bytes <= 0) return 2;
        value = (uint64_t)pages * bytes;
        width = 8;
    } else if (p->api) {
        // Limited DarwinAPI bridge. Never copy arbitrary kernel records or
        // pointer-bearing application data between guest and host ABIs.
        if (strcmp(key, "kern.osversion") && strcmp(key, "kern.osrelease")) return 2;
        int (*read_key)(const char *, void *, size_t *, void *, size_t) = bx_symbol(p, "sysctlbyname");
        char buf[256] = {0};
        size_t n = sizeof buf;
        if (!read_key || read_key(key, buf, &n, NULL, 0) || !n || n > sizeof buf || buf[n-1]) return 2;
        return copyout(p, dst, len, buf, n);
    } else return 2;
    if (str) return copyout(p, dst, len, str, strlen(str) + 1);
    return copyout(p, dst, len, &value, width);
}

int bx_sysctl(struct bx_process *p, const uint64_t *args, bool by_name) {
    uint64_t a = bx_strip(args[0]);
    const char *key;
    if (by_name) {
        key = bx_string(p, a, 256);
        if (!key) return 14;
        ++args;
    } else {
        uint32_t mib[2];
        if ((uint32_t)args[1] != 2) return 2;
        if (!bx_access(p, a, sizeof mib, BX_R)) return 14;
        memcpy(mib, p->ram + a, sizeof mib);
        key = sysctl_name(mib[0], mib[1]);
        args += 2;
    }
    if (args[2] || args[3]) return 1;
    return query(p, key, bx_strip(args[0]), bx_strip(args[1]));
}

static int proc_info(struct bx_process *p, uint64_t *out) {
    uint64_t *x = p->cpu.x, addr = bx_strip(x[3]);
    uint8_t buf[56] = {0};
    size_t n = 0;
    int err = 0;
    if ((uint32_t)x[0] != bx_pid(p)) err = 3;
    else if (x[1] == 30) {
        memcpy(buf, &p->loader->platform, 4);
        n = 4;
    } else if (x[1] == 17) {
        memcpy(buf, p->loader->uuid, 16);
        uint64_t pid = bx_pid(p);
        memcpy(buf + 16, &pid, 8);
        n = sizeof buf;
    } else err = 22;
    if (!err && (uint32_t)x[4] < n) err = 12;
    if (!err && !bx_access(p, addr, n, BX_W)) err = 14;
    if (err) memcpy(p->ram + p->tls + 128, &err, 4);
    else { memcpy(p->ram + addr, buf, n); *out = n; }
    return -1;
}

int bx_mincore(struct bx_process *p, const uint64_t *args) {
    uint64_t addr = bx_strip(args[0]), n = args[1], vec = bx_strip(args[2]);
    if (!n || n > BX_HEAP || (addr & (BX_DARWIN_PAGE - 1))) return 22;
    uint64_t count = (n + BX_DARWIN_PAGE - 1) / BX_DARWIN_PAGE;
    if (!bx_access(p, vec, count, BX_W)) return 14;
    if (!bx_access(p, addr, n, BX_PRESENT) && !bx_access(p, addr, n, BX_R)) return 12;
    unsigned char residency[BX_DARWIN_PAGE / BX_PAGE];
    for (uint64_t i = 0; i < count; ++i) {
        if (mincore(p->ram + addr + i * BX_DARWIN_PAGE, BX_DARWIN_PAGE, residency)) return 12;
        uint8_t resident = 0;
        for (size_t j = 0; j < sizeof residency; ++j) resident |= residency[j] & 1;
        p->ram[vec + i] = resident;
    }
    return 0;
}

int bx_vm_allocate(struct bx_process *p, uint64_t *address, size_t size, bool anywhere) {
    uint64_t args[] = {*address, size, BX_R | BX_W, anywhere ? 0x1002 : 0x1012};
    if (!anywhere && *address < p->size && size <= p->size - *address) {
        for (size_t i = 0; i < size; i += BX_PAGE)
            if (p->pages[(*address + i) / BX_PAGE]) return 3;
    }
    return bx_vm_trap(p, 197, args, address) ? 3 : 0;
}

int bx_vm_free(struct bx_process *p, uint64_t addr, size_t size) {
    uint64_t args[] = {addr, size, 0, 0}, ignored;
    return size && bx_vm_trap(p, 73, args, &ignored) ? 1 : 0;
}

static int region(struct bx_process *p, uint64_t *x) {
    uint64_t addr = bx_strip(x[1]), size = bx_strip(x[2]), data = bx_strip(x[4]);
    uint64_t count = bx_strip(x[5]), obj = bx_strip(x[6]);
    if (x[3] != 9 || !bx_access(p, addr, 8, BX_R | BX_W) || !bx_access(p, size, 8, BX_W) ||
        !bx_access(p, data, 36, BX_W) || !bx_access(p, count, 4, BX_R | BX_W) ||
        !bx_access(p, obj, 4, BX_W)) return 4;
    uint64_t pos;
    uint32_t words;
    memcpy(&words, p->ram + count, 4);
    if (words < 9) return 4;
    memcpy(&pos, p->ram + addr, 8);
    pos &= -(uint64_t)BX_PAGE;
    if (pos >= p->size) return 1;
    while (pos < p->size && !p->pages[pos / BX_PAGE]) pos += BX_PAGE;
    if (pos == p->size) return 1;
    unsigned flags = p->pages[pos / BX_PAGE];
    uint64_t end = pos + BX_PAGE;
    while (pos && p->pages[pos / BX_PAGE - 1] == flags) pos -= BX_PAGE;
    while (end < p->size && p->pages[end / BX_PAGE] == flags) end += BX_PAGE;
    uint64_t bytes = end - pos;
    uint32_t info[] = {flags & 7, flags & 7, 1, 0, 0, 0, 0, 0, 0};
    words = 9;
    memcpy(p->ram + addr, &pos, 8);
    memcpy(p->ram + size, &bytes, 8);
    memcpy(p->ram + data, info, sizeof info);
    memcpy(p->ram + count, &words, 4);
    memset(p->ram + obj, 0, 4);
    return 0;
}

static int vm_call(struct bx_process *p, enum call nr, uint64_t *x) {
    if ((uint32_t)x[0] != BX_TASK_PORT) return 4;
    uint64_t a = bx_strip(x[1]), n = x[2], b = bx_strip(x[3]), c = bx_strip(x[4]);
    uint64_t addr = 0;
    switch (nr) {
    case BX_vm_allocate: case BX_mach_vm_allocate:
        if (!bx_access(p, a, 8, BX_R | BX_W)) return 4;
        memcpy(&addr, p->ram + a, 8);
        if (bx_vm_allocate(p, &addr, n, b & 1)) return 3;
        memcpy(p->ram + a, &addr, 8);
        return 0;
    case BX_vm_deallocate: case BX_mach_vm_deallocate: return bx_vm_free(p, a, n);
    case BX_vm_protect: case BX_mach_vm_protect: {
        uint64_t args[] = {a, n, c, 0};
        return b || bx_vm_trap(p, 74, args, &addr) ? 2 : 0;
    }
    case BX_vm_read: case BX_mach_vm_read:
        if (n > BX_HEAP || !bx_access(p, a, n, BX_R) ||
            !bx_access(p, b, 8, BX_W) || !bx_access(p, c, 4, BX_W)) return 1;
        if (n && bx_vm_allocate(p, &addr, n, true)) return 3;
        if (n) memcpy(p->ram + addr, p->ram + a, n);
        memcpy(p->ram + b, &addr, 8);
        memcpy(p->ram + c, &n, 4);
        return 0;
    case BX_vm_read_overwrite: case BX_mach_vm_read_overwrite: case BX_vm_copy: case BX_mach_vm_copy:
        if (!bx_access(p, a, n, BX_R) || !bx_access(p, b, n, BX_W)) return 1;
        if (nr == BX_vm_read_overwrite || nr == BX_mach_vm_read_overwrite) {
            if (!bx_access(p, c, 8, BX_W)) return 1;
            memcpy(p->ram + c, &n, 8);
        }
        if (n) memmove(p->ram + b, p->ram + a, n);
        return 0;
    case BX_vm_region_64: case BX_mach_vm_region: return region(p, x);
    case BX_task_threads: {
        if (!bx_access(p, a, 8, BX_W) || !bx_access(p, n, 4, BX_W)) return 4;
        uint32_t ports[BX_THREADS], count = 0;
        for (unsigned i = 0; i < BX_THREADS; ++i) {
            struct bx_process *q = p->task->thread[i];
            if (q && !q->finished && !q->thread_exit) ports[count++] = q->port;
        }
        if (count && bx_vm_allocate(p, &addr, count * 4u, true)) return 3;
        memcpy(p->ram + addr, ports, count * 4u);
        memcpy(p->ram + a, &addr, 8);
        memcpy(p->ram + n, &count, 4);
        return 0;
    }
    default: return 4;
    }
}

int bx_kernel_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]);
    int err = 0;
    static const int traps[] = {
        [BX_getuid] = 24, [BX_geteuid] = 25, [BX_getgid] = 47, [BX_getegid] = 43,
        [BX_getppid] = 39, [BX_thread_selfid] = 372, [BX_mmap] = 197, [BX_munmap] = 73,
        [BX_mprotect] = 74, [BX_mincore] = 78, [BX_madvise] = 75, [BX_read] = 3,
        [BX_write] = 4, [BX_close] = 6
    };
    if (nr <= BX_close && traps[nr]) err = bx_bsd(p, traps[nr], x, out);
    else if (nr >= BX_vm_allocate) *out = vm_call(p, nr, x);
    else switch (nr) {
    case BX_sysctl: case BX_sysctlbyname: err = bx_sysctl(p, x, nr == BX_sysctlbyname); break;
    case BX_proc_pidinfo: return proc_info(p, out);
    case BX_getpagesize: *out = BX_DARWIN_PAGE; break;
    case BX_mach_continuous_time: case BX_mach_approximate_time:
    case BX_mach_continuous_approximate_time: case BX_mach_wait_until: {
        struct timespec ts;
        clock_gettime(nr == BX_mach_approximate_time || nr == BX_mach_wait_until ?
                      CLOCK_MONOTONIC : CLOCK_BOOTTIME, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        if (nr != BX_mach_wait_until) *out = now;
        else if (x[0] > now) {
            uint64_t ns = x[0] - now;
            if (bx_delay(p, (struct timespec){ns / 1000000000, ns % 1000000000}, NULL)) *out = 14;
        }
        break;
    }
    case BX_sys_icache_invalidate: case BX_sys_dcache_flush:
        if (!bx_access(p, a, x[1], BX_R)) return 139;
        if (nr == BX_sys_icache_invalidate && bloodx86_engine_invalidate(p->engine) != 1) return 126;
        break;
    default: return 132;
    }
    if (err == 4 && (nr == BX_read || nr == BX_write) && bx_restart(p, false, out)) return -1;
    if (err) return bx_errno(p, out, err);
    return -1;
}
