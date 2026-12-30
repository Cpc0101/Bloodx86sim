#define _GNU_SOURCE
#include "internal.h"
#include "diagnostics.h"
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

// GDB Remote Serial Protocol for a single guest, over a same-uid local
// socket. All addresses and register numbers belong to the simulated CPU.
enum { PACKET = 8192, BREAKPOINTS = 64 };
struct debugger {
    struct bx_process *process;
    int fd;
    bool noack, initial;
    unsigned selected, run_tid, step_tid, stepped_tid, poll_counter;
    int signal;
    uint64_t bp[BREAKPOINTS];
    size_t count;
    char previous[PACKET + 5];
    size_t previous_size;
};

static int local_peer(const char *path) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (!*path || strlen(path) >= sizeof(addr.sun_path)) { errno = EINVAL; return -1; }
    strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int peer = -1;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr))) goto out;
    struct stat bound;
    if (lstat(path, &bound)) goto out;
    if (!chmod(path, 0600) && !listen(fd, 1)) {
        fprintf(stderr, "blood arm64host: waiting for GDB at %s\n", path);
        do peer = accept4(fd, NULL, NULL, SOCK_CLOEXEC); while (peer < 0 && errno == EINTR);
    }
    struct stat now;
    if (!lstat(path, &now) && now.st_dev == bound.st_dev && now.st_ino == bound.st_ino)
        unlink(path);
    if (peer >= 0) {
        struct ucred cred;
        socklen_t len = sizeof(cred);
        if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &cred, &len) || cred.uid != geteuid()) {
            close(peer);
            peer = -1;
            errno = EPERM;
        }
    }
out:
    close(fd);
    return peer;
}

static const char hex[] = "0123456789abcdef";

static int digit(int c) {
    if ('0' <= c && c <= '9') return c-'0';
    if ('a' <= c && c <= 'f') return c-'a'+10;
    if ('A' <= c && c <= 'F') return c-'A'+10;
    return -1;
}

static char *encode(char *out, const void *src, size_t n) {
    const uint8_t *data = src;
    for (size_t i = 0; i < n; ++i) {
        *out++ = hex[data[i] >> 4];
        *out++ = hex[data[i] & 15];
    }
    *out = 0;
    return out;
}

static int send_all(int fd, const char *buf, size_t n) {
    while (n) {
        ssize_t sent = send(fd, buf, n, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;
        n -= sent;
        buf += sent;
    }
    return 0;
}

static int reply(struct debugger *g, const char *msg) {
    uint8_t sum = 0;
    size_t i = 0;
    g->previous[i++] = '$';
    while (*msg) {
        if (i > PACKET) return -1;
        sum += *msg;
        g->previous[i++] = *msg++;
    }
    g->previous[i++] = '#';
    encode(g->previous + i, &sum, 1);
    g->previous_size = i + 2;
    return send_all(g->fd, g->previous, g->previous_size);
}

static int byte(int fd) {
    uint8_t b;
    ssize_t n;
    do n = read(fd, &b, 1); while (n < 0 && errno == EINTR);
    return n == 1 ? b : -1;
}

static int packet(struct debugger *g, char *out) {
    for (;;) {
        int c = byte(g->fd);
        if (c < 0) return -1;
        if (c == '-') {
            if (send_all(g->fd, g->previous, g->previous_size)) return -1;
        }
        if (c == 3) { strcpy(out, "?"); g->signal = 2; return 0; }
        if (c != '$') continue;
        uint8_t sum = 0;
        size_t n = 0;
        while ((c = byte(g->fd)) != '#') {
            if (c < 0 || n >= PACKET) return -1;
            sum += c;
            out[n++] = c;
        }
        out[n] = 0;
        int hi = digit(byte(g->fd));
        int lo = digit(byte(g->fd));
        bool ok = hi >= 0 && lo >= 0 && (hi * 16 + lo) == sum;
        if (!g->noack && send_all(g->fd, ok ? "+" : "-", 1)) return -1;
        if (ok) return 0;
    }
}

// The session runs with task->gate held. Other threads may have yielded
// in an ABI call, but no other thread can mutate guest registers or memory.
// Keep numerical IDs (not pointers) across resumes, since an exited guest
// thread can be reaped and its slot reused before the next stop.
static unsigned tid(const struct bx_process *p) {
    return p->port - BX_TASK_PORT;
}

static struct bx_process *find(struct debugger *g, uint64_t id) {
    if (!id) return g->process;
    if (id > UINT32_MAX - BX_TASK_PORT) return NULL;
    struct bx_process *p = bx_find_thread(g->process, id + BX_TASK_PORT, true);
    return p && !p->finished ? p : NULL;
}

static int thread_list(struct debugger *g) {
    char buf[10 * BX_THREADS + 1];
    size_t n = 0;
    for (unsigned i = 0; i < BX_THREADS; ++i) {
        const struct bx_process *p = g->process->task->thread[i];
        if (p && !p->finished) n += snprintf(buf+n, sizeof buf-n, "%c%x", n ? ',' : 'm', tid(p));
    }
    return reply(g, n ? buf : "l");
}

// Require exactly the delimiters specified by the packet type. strtoul
// also accepts whitespace, minus signs and partially valid numbers.
static bool number(const char **pos, uint64_t *value, int end) {
    const char *s = *pos;
    uint64_t v = 0;
    if (digit(*s) < 0) return false;
    while (digit(*s) >= 0) {
        if (v > UINT64_MAX / 16) return false;
        v = v * 16 + (unsigned)digit(*s++);
    }
    if (*s != end) return false;
    *pos = s + (end != 0);
    *value = v;
    return true;
}

static bool decode(void *dest, const char *src, size_t n) {
    if (strlen(src) != 2*n) return false;
    uint8_t *data = dest;
    for (size_t i = 0; i < n; ++i) {
        int hi = digit(src[2*i]), lo = digit(src[2*i+1]);
        if (hi < 0 || lo < 0) return false;
        data[i] = hi * 16 + lo;
    }
    return true;
}

static int describe(struct debugger *g, const char *range) {
    uint64_t start, len;
    if (!number(&range, &start, ',') || !number(&range, &len, 0) || !len)
        return reply(g, "E01");
    char xml[PACKET];
    size_t n = snprintf(xml, sizeof xml,
        "<target><architecture>aarch64</architecture><feature name=\"org.gnu.gdb.aarch64.core\">");
    for (unsigned i = 0; i < 31; ++i)
        n += snprintf(xml+n, sizeof xml-n, "<reg name=\"x%u\" bitsize=\"64\"/>", i);
    n += snprintf(xml+n, sizeof xml-n,
        "<reg name=\"sp\" bitsize=\"64\" type=\"data_ptr\"/>"
        "<reg name=\"pc\" bitsize=\"64\" type=\"code_ptr\"/>"
        "<reg name=\"cpsr\" bitsize=\"32\"/></feature>"
        "<feature name=\"org.gnu.gdb.aarch64.fpu\">"
        "<vector id=\"v2d\" type=\"ieee_double\" count=\"2\"/>"
        "<vector id=\"v4s\" type=\"ieee_single\" count=\"4\"/>"
        "<vector id=\"v2u\" type=\"uint64\" count=\"2\"/>"
        "<vector id=\"v4u\" type=\"uint32\" count=\"4\"/>"
        "<vector id=\"v8u\" type=\"uint16\" count=\"8\"/>"
        "<vector id=\"v16u\" type=\"uint8\" count=\"16\"/>"
        "<union id=\"neon\"><field name=\"d\" type=\"v2d\"/>"
        "<field name=\"s\" type=\"v4s\"/><field name=\"u64\" type=\"v2u\"/>"
        "<field name=\"u32\" type=\"v4u\"/><field name=\"u16\" type=\"v8u\"/>"
        "<field name=\"u8\" type=\"v16u\"/></union>");
    for (unsigned i = 0; i < 32; ++i)
        n += snprintf(xml+n, sizeof xml-n, "<reg name=\"v%u\" bitsize=\"128\" type=\"neon\"/>", i);
    n += snprintf(xml+n, sizeof xml-n,
        "<reg name=\"fpsr\" bitsize=\"32\"/><reg name=\"fpcr\" bitsize=\"32\"/></feature></target>");
    if (n >= sizeof xml) return reply(g, "E01");
    if (start >= n) return reply(g, "l");
    char chunk[PACKET + 1];
    size_t size = len < n - start ? (size_t)len : n - start;
    chunk[0] = start + size < n ? 'm' : 'l';
    memcpy(chunk+1, xml+start, size);
    chunk[1+size] = 0;
    return reply(g, chunk);
}

enum { REGS = 68, ALL_BYTES = 33*8 + 4 + 32*16 + 8 };

static size_t width(unsigned id) {
    return id < 33 ? 8 : id == 33 || id >= 66 ? 4 : 16;
}

static void move_bytes(void *reg, uint8_t *buf, size_t n, bool write) {
    if (write) memcpy(reg, buf, n);
    else memcpy(buf, reg, n);
}

// The guest host ABI stores the two halves of a vector in separate
// arrays. GDB wants a single little-endian 128-bit value for each Vn.
static int registers(struct debugger *g, unsigned from, unsigned to, const char *src) {
    struct bx_process *p = find(g, g->selected);
    if (!p || from >= to || to > REGS) return reply(g, "E01");
    a64_core_GuestState *cpu = &p->cpu;
    uint8_t raw[ALL_BYTES], *b = raw;
    const size_t n = to-from == 1 ? width(from) : ALL_BYTES;
    // Decode the entire message first so malformed packets are atomic.
    if (src && !decode(raw, src, n)) return reply(g, "E01");
    for (unsigned i = from; i < to; ++i) {
        if (i < 31) move_bytes(&cpu->x[i], b, 8, src);
        else if (i == 31) move_bytes(&cpu->sp, b, 8, src);
        else if (i == 32) move_bytes(&cpu->pc, b, 8, src);
        else if (i == 33) move_bytes(&cpu->nzcv, b, 4, src);
        else if (i < 66) {
            move_bytes(&cpu->v_lo[i-34], b, 8, src);
            move_bytes(&cpu->v_hi[i-34], b+8, 8, src);
        } else if (i == 66) move_bytes(&p->local.fpsr, b, 4, src);
        else move_bytes(&p->local.fpcr, b, 4, src);
        b += width(i);
    }
    if (src) {
        cpu->nzcv &= 0xf0000000;
        p->local.fpsr &= 0xf800009f;
        p->local.fpcr &= 0x07c80000;
        p->local.width = 0;
        return reply(g, "OK");
    }
    char out[2*ALL_BYTES+1];
    encode(out, raw, n);
    return reply(g, out);
}

static int memory(struct debugger *g, const char *s, bool write) {
    uint64_t a, n;
    if (!number(&s, &a, ',') || !number(&s, &n, write ? ':' : 0) || !n || n > PACKET/2)
        return reply(g, "E01");
    struct bx_process *p = g->process;
    a = bx_strip(a);
    if (!bx_access(p, a, n, write ? BX_W : BX_R)) return reply(g, "E14");
    if (write) {
        uint8_t tmp[PACKET/2];
        if (!decode(tmp, s, n)) return reply(g, "E01");
        // A debugger must not invalidate an in-flight instruction or W^X.
        for (uint64_t i = a/BX_PAGE; i <= (a+n-1)/BX_PAGE; ++i)
            if (p->pages[i] & BX_X) return reply(g, "E14");
        memcpy(p->ram+a, tmp, n);
        for (unsigned i = 0; i < BX_THREADS; ++i)
            if (p->task->thread[i]) p->task->thread[i]->local.width = 0;
        return reply(g, "OK");
    }
    char data[PACKET+1];
    encode(data, p->ram+a, n);
    return reply(g, data);
}

static bool has_bp(const struct debugger *g, uint64_t pc) {
    for (size_t i = 0; i < g->count; ++i) if (g->bp[i] == pc) return true;
    return false;
}

static int breakpoint(struct debugger *g, const char *s, bool add) {
    uint64_t addr, size;
    if (!number(&s, &addr, ',') || !number(&s, &size, 0) || size != 4 || (addr & 3))
        return reply(g, "E01");
    if (add) {
        if (!bx_access(g->process, addr, 4, BX_X)) return reply(g, "E14");
        if (!has_bp(g, addr)) {
            if (g->count == BREAKPOINTS) return reply(g, "E1c");
            g->bp[g->count++] = addr;
        }
    } else {
        for (size_t i = 0; i < g->count; ++i)
            if (g->bp[i] == addr) { g->bp[i] = g->bp[--g->count]; break; }
    }
    return reply(g, "OK");
}

static int stopped(struct debugger *g) {
    char response[48];
    snprintf(response, sizeof response, "T%02xthread:%x;", g->signal, tid(g->process));
    return reply(g, response);
}

static bool parse_tid(const char *s, uint64_t *id) {
    if (!strcmp(s, "-1")) { *id = 0; return true; }
    return number(&s, id, 0);
}

// Support a single-step action on one thread plus the default continue
// action (vCont;s:N;c). A blocking system call can require a peer to run.
static bool resume(struct debugger *g, char *q) {
    uint64_t id = g->run_tid;
    bool step = *q == 's';
    if (*q == 'v') {
        char *next = q+6;
        bool first = true;
        while (next) {
            char *s = strsep(&next, ";");
            if (*s != 's' && *s != 'c') return false;
            uint64_t which = 0;
            if (s[1] && (s[1] != ':' || !parse_tid(s+2, &which) || !find(g, which))) return false;
            if (*s == 's') {
                if (step) return false;
                step = true;
                id = which;
            }
            first = false;
        }
        if (first) return false;
    } else if (q[1]) {
        uint64_t pc;
        const char *s = q+1;
        struct bx_process *p = find(g, id);
        if (!p || !number(&s, &pc, 0) || (pc & 3) || !bx_access(p, pc, 4, BX_X)) return false;
        p->cpu.pc = pc;
    }
    if (step && !find(g, id)) return false;
    g->step_tid = step ? (id ? id : tid(g->process)) : 0;
    g->stepped_tid = 0;
    return true;
}

// Stream GDB console output in bounded hex packets so the total report
// need not fit in memory. In ack mode retain each packet until accepted.
static ssize_t console_write(void *cookie, const char *src, size_t len) {
    struct debugger *g = cookie;
    char data[PACKET + 1];
    data[0] = 'O';
    for (size_t i = 0; i < len;) {
        size_t n = len - i;
        if (n > (PACKET-1)/2) n = (PACKET-1)/2;
        encode(data+1, src+i, n);
        int ack;
        do {
            if (reply(g, data)) return 0;
            ack = g->noack ? '+' : byte(g->fd);
        } while (ack == '-');
        if (ack != '+') return 0;
        i += n;
    }
    return len;
}

static int monitor(struct debugger *g, const char *request) {
    char command[16];
    size_t n = strlen(request)/2;
    if (n >= sizeof command || !decode(command, request, n) || memchr(command, 0, n))
        return reply(g, "E01");
    command[n] = 0;
    struct bx_process *p = find(g, g->selected);
    if (!p) return reply(g, "E01");
    FILE *f = fopencookie(g, "w", (cookie_io_functions_t){.write = console_write});
    if (!f) return reply(g, "E01");
    int unknown = 0;
    if (!strcmp(command, "gbt")) bx_guest_stacks(p, f);
    else if (!strcmp(command, "images")) bx_guest_images(p, f);
    else if (!strcmp(command, "help"))
        fputs("gbt     Guest registers and stack traces for all live threads\n"
              "images  Guest Mach-O load addresses and paths\n", f);
    else unknown = 1;
    int failed = ferror(f);
    if (fclose(f) || failed) return -1;
    return reply(g, unknown ? "E01" : "OK");
}

enum { RESUMED = -1, DETACHED = -2 };
#define STARTS(s, str) (!strncmp((s), str, sizeof(str)-1))

static int session(struct debugger *g) {
    char q[PACKET+1], data[PACKET+1];
    while (packet(g, q) == 0) {
        uint64_t id;
        int rc;
        if (STARTS(q, "qSupported")) {
            rc = reply(g, "PacketSize=2000;QStartNoAckMode+;qXfer:features:read+;vContSupported+");
        } else if (!strcmp(q, "QStartNoAckMode")) {
            rc = reply(g, "OK");
            g->noack = true;
        } else if (STARTS(q, "qXfer:features:read:target.xml:")) {
            rc = describe(g, q + sizeof("qXfer:features:read:target.xml:")-1);
        } else if (STARTS(q, "qRcmd,")) {
            rc = monitor(g, q + sizeof("qRcmd,")-1);
        } else if (!strcmp(q, "qAttached")) rc = reply(g, "1");
        else if (!strcmp(q, "qC")) {
            snprintf(data, sizeof data, "QC%x", tid(g->process));
            rc = reply(g, data);
        } else if (STARTS(q, "qThreadExtraInfo,")) {
            struct bx_process *p = parse_tid(q+sizeof("qThreadExtraInfo,")-1, &id) ? find(g, id) : NULL;
            if (!p) rc = reply(g, "E01");
            else {
                const char *name = *p->name ? p->name : p->slot ? "worker" : "main";
                encode(data, name, strnlen(name, sizeof p->name));
                rc = reply(g, data);
            }
        } else if (!strcmp(q, "qfThreadInfo")) rc = thread_list(g);
        else if (!strcmp(q, "qsThreadInfo")) rc = reply(g, "l");
        else if (!strcmp(q, "qOffsets")) rc = reply(g, "Text=0;Data=0;Bss=0");
        else if (*q == 'H' && (q[1] == 'c' || q[1] == 'g')) {
            if (!parse_tid(q+2, &id) || !find(g, id)) rc = reply(g, "E01");
            else {
                if (q[1] == 'g') g->selected = id;
                else g->run_tid = id;
                rc = reply(g, "OK");
            }
        } else if (*q == 'T') rc = reply(g, parse_tid(q+1, &id) && id && find(g, id) ? "OK" : "E01");
        else if (*q == '!') rc = reply(g, "OK");
        else if (*q == '?') rc = stopped(g);
        else if (!strcmp(q, "g") || *q == 'G') rc = registers(g, 0, REGS, *q == 'G' ? q+1 : NULL);
        else if (*q == 'p' || *q == 'P') {
            const char *s = q+1;
            if (!number(&s, &id, *q == 'p' ? 0 : '=') || id >= REGS) rc = reply(g, "E01");
            else rc = registers(g, id, id+1, *q == 'p' ? NULL : s);
        } else if (*q == 'm' || *q == 'M') rc = memory(g, q+1, *q == 'M');
        else if ((*q == 'Z' || *q == 'z') && (q[1] == '0' || q[1] == '1') && q[2] == ',')
            rc = breakpoint(g, q+3, *q == 'Z');
        else if (!strcmp(q, "vCont?")) rc = reply(g, "vCont;c;s");
        else if (*q == 's' || *q == 'c' || STARTS(q, "vCont;")) {
            if (resume(g, q)) return RESUMED;
            rc = reply(g, "E01");
        } else if (*q == 'D') {
            reply(g, "OK");
            return DETACHED;
        } else if (*q == 'k' || STARTS(q, "vKill")) {
            reply(g, "OK");
            return 125;
        } else rc = reply(g, "");
        if (rc) break;
    }
    return 125;
}

static void disconnect(struct bx_task *t) {
    close(t->debugger->fd);
    free(t->debugger);
    t->debugger = NULL;
}

static int pause_guest(struct bx_process *p, int signal) {
    struct debugger *g = p->task->debugger;
    g->process = p;
    g->signal = signal;
    g->selected = tid(p);
    g->run_tid = 0;
    int code = !g->initial && stopped(g) ? 125 : session(g);
    g->initial = false;
    // Don't retain the stopped thread's address after it can be reaped.
    g->process = NULL;
    if (code != RESUMED) disconnect(p->task);
    return code == DETACHED ? RESUMED : code;
}

int bx_debug_before(struct bx_process *p, unsigned *blocks) {
    struct debugger *g = p->task->debugger;
    int signal = g->initial || g->stepped_tid == tid(p) || has_bp(g, p->cpu.pc) ? 5 : 0;
    if (!signal && !(g->poll_counter++ & 63)) {
        uint8_t c;
        ssize_t n = recv(g->fd, &c, 1, MSG_DONTWAIT | MSG_PEEK);
        if (!n || (n < 0 && errno != EAGAIN && errno != EINTR)) return 125;
        if (n == 1 && (c == 3 || c == '+' || c == '-')) {
            byte(g->fd);
            if (c == 3) signal = 2;
            if (c == '-' && send_all(g->fd, g->previous, g->previous_size)) return 125;
        }
    }
    if (signal) {
        int code = pause_guest(p, signal);
        if (code >= 0 || !p->task->debugger) return code;
    }
    if (g->step_tid == tid(p)) {
        g->stepped_tid = tid(p);
        g->step_tid = 0;
        *blocks = 0;
    } else if (g->count) *blocks = 0;
    else if (*blocks > 8) *blocks = 8;
    return RESUMED;
}

int bx_debug_exception(struct bx_process *p) {
    unsigned reason = p->cpu.exit_reason;
    unsigned signal = reason == BX_BRK ? 5 : reason == BX_UNIMPL ? 4 : reason == BX_FAULT ? 11 : 0;
    if (!signal) return 126;
    return pause_guest(p, signal);
}

void bx_debug_close(struct bx_task *t) {
    if (!t->debugger) return;
    char data[8];
    snprintf(data, sizeof data, "W%02x", t->status & 255);
    reply(t->debugger, data);
    disconnect(t);
}

int bx_debug(struct bx_process *p, const char *path) {
    struct debugger *g = calloc(1, sizeof *g);
    if (!g) return 126;
    g->fd = local_peer(path);
    if (g->fd < 0) { perror("arm64host GDB"); free(g); return 126; }
    g->initial = true;
    p->task->debugger = g;
    return RESUMED;
}
