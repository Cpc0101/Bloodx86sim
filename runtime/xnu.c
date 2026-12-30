#define _GNU_SOURCE
#include "events.h"
#include "storage.h"
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CARRY (UINT64_C(1) << 29)

// BSD traps set carry and return a Darwin errno in x0. Mach traps return
// kern_return_t or a task-local port name.
static int darwin_errno(void) {
    switch (errno) {
    case EAGAIN: return 35;
    case EOVERFLOW: return 84;
    case ENOSYS: return 78;
    case EINTR: case EINVAL: case EBADF: case EIO: case EPIPE:
    case ENOMEM: case EFAULT: case EACCES: return errno;
    default: return 5;
    }
}

int bx_console_io(struct bx_process *p, int fd, bool nonblock, bool writing,
                  const uint64_t *args, uint64_t *out) {
    uint64_t addr = bx_strip(args[1]), n = args[2];
    if (fd < 0 || fd > 2 || (writing ? fd == 0 : fd != 0)) return 9;
    struct bx_file *original = p->task->fs->files[args[0]];
    if (n > INT32_MAX) return 22;
    if (!n) { *out = 0; return 0; }
    if (!bx_access(p, addr, n, writing ? BX_R : BX_W)) return 14;
    // A guest waiting for a controller on stdin must not prevent its
    // presentation or dispatch workers from taking the execution gate.
    // Keep the actual copy under the gate and revalidate after each wait.
    struct bx_task *t = p->task;
    if (nonblock || t->workers || t->timer_due || t->family) {
        int flags = fcntl(fd, F_GETFL);
        if (flags < 0) return darwin_errno();
        if (!(flags & O_NONBLOCK)) {
            struct pollfd item = {(int)fd, writing ? POLLOUT : POLLIN, 0};
            for (;;) {
                int ready = poll(&item, 1, 0);
                if (ready < 0) return darwin_errno();
                if (ready) break;
                if (nonblock) return 35;
                if (t->stopping || (p->pending & ~p->sigmask)) return 4;
                bx_event_wait(p, bx_after_ns(5000000));
                if (t->fs->files[args[0]] != original) return 9;
                if (!bx_access(p, addr, n, writing ? BX_R : BX_W)) return 14;
            }
            if (writing && n > 4096) {
                // Linux POLLOUT guarantees PIPE_BUF, not space for a
                // potentially very large guest write.
                struct stat st;
                if (!fstat(fd, &st) && !S_ISREG(st.st_mode)) n = 4096;
            }
        }
    }
    ssize_t rc = writing ? write(fd, p->ram + addr, n) : read(fd, p->ram + addr, n);
    if (rc < 0) return darwin_errno();
    *out = rc;
    return 0;
}

uint32_t bx_pid(struct bx_process *p) {
    uint32_t (*darwin)(void) = bx_symbol(p, "getpid");
    return darwin ? darwin() : (uint32_t)getpid();
}

int bx_bsd(struct bx_process *p, int32_t nr, const uint64_t *args, uint64_t *out) {
    switch (nr) {
    case 2: case 7: case 37: case 117: {
        int err = bx_process_trap(p, nr, args, out);
        if (!err && nr == 2) p->cpu.x[1] = *out == 0;
        return err;
    }
    case 313: case 314: case 315: case 316: case 317: case 318: case 319: case 320: case 421:
        return bx_aio_trap(p, nr, args, out);
    case 515: case 516: case 544:
        return bx_ulock_trap(p, nr, args, out);
    case 93: case 230: case 362: case 363: case 369: case 394: case 395: case 407: case 417:
        return bx_event_trap(p, nr, args, out);
    case 59: return bx_relaunch(p, args[0], args[1], args[2]);
    case 48: return bx_mask_call(p, args[0], bx_strip(args[1]), bx_strip(args[2]));
    case 5: case 10: case 33: case 41: case 42: case 90: case 92: case 95:
    case 29: case 30: case 31: case 32: case 97: case 98: case 104: case 105: case 106:
    case 118: case 128: case 131: case 136: case 137: case 133: case 134: case 135:
    case 153: case 154: case 199: case 201: case 220: case 221: case 228: case 229:
    case 34: case 35: case 234: case 235: case 236: case 237: case 238: case 239: case 240: case 241:
    case 60: case 344: case 463:
    case 338: case 339: case 340: case 345: case 346: case 347:
        return bx_files(p, nr, args, out);
    case 3: case 4: case 6:
        return bx_files(p, nr, args, out);
    case 20: case 24: case 25: case 39: case 43: case 47: {
        const char *name = nr == 20 ? "getpid" : nr == 24 ? "getuid" : nr == 25 ? "geteuid" :
                           nr == 39 ? "getppid" : nr == 43 ? "getegid" : "getgid";
        uint32_t (*darwin)(void) = bx_symbol(p, name);
        if (darwin) *out = darwin();
        else if (nr == 20) *out = getpid();
        else if (nr == 24) *out = getuid();
        else if (nr == 25) *out = geteuid();
        else if (nr == 39) *out = getppid();
        else if (nr == 43) *out = getegid();
        else *out = getgid();
        return 0;
    }
    case 78: return bx_mincore(p, args);
    case 202: return bx_sysctl(p, args, false);
    case 294: return bx_shared_region(p, bx_strip(args[0]));
    case 73: case 74: case 75: case 197:
        return bx_vm_trap(p, nr, args, out);
    case 116: {
        uint64_t tv = bx_strip(args[0]), tz = bx_strip(args[1]);
        if ((tv && !bx_access(p, tv, 16, BX_W)) || (tz && !bx_access(p, tz, 8, BX_W))) return 14;
        struct timespec ts;
        if (clock_gettime(CLOCK_REALTIME, &ts)) return darwin_errno();
        uint64_t data[2] = {(uint64_t)ts.tv_sec, (uint64_t)(ts.tv_nsec / 1000)};
        if (tv) memcpy(p->ram + tv, data, sizeof data);
        if (tz) memset(p->ram + tz, 0, 8);
        return 0;
    }
    case 372: {
        *out = p->port;
        return 0;
    }
    default: return 78;
    }
}

int bx_svc(struct bx_process *p) {
    a64_core_GuestState *cpu = &p->cpu;
    if (cpu->exit_imm == 0xfffe) {
        cpu->x[0] = bx_frame_wake(p);
        return -1;
    }
    if (cpu->exit_imm == 0x81) return bx_libsystem(p);
    const uint64_t *args = cpu->x;
    int32_t nr = (int32_t)cpu->x[16];
    if (!nr) nr = (int32_t)*args++; // indirect BSD syscall
    if (nr == 1 && cpu->exit_imm == 0x80) return *args & 255;
    uint64_t out = 0;
    int error = 0;
    if (cpu->exit_imm != 0x80) error = 78;
    else if (nr < 0) out = bx_mach_trap(p, nr, args);
    else error = bx_bsd(p, nr, args, &out);
    if (error == BX_REPLACE) return BX_REPLACE;
    if (error == 4 && (nr == 3 || nr == 4 || nr == 7 || nr == 29 || nr == 30 ||
                       nr == 92 || nr == 131 || nr == 133) && bx_restart(p, false, &out)) return -1;
    if (error) cpu->x[1] = 0;
    cpu->x[0] = error ? (unsigned)error : out;
    cpu->nzcv = (cpu->nzcv & ~CARRY) | (error ? CARRY : 0);
    return -1;
}
