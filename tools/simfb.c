// SFBR interoperability on Linux. Layout and clock domains follow the
// public SIMFB protocol. A POSIX shm name /foo maps to /dev/shm/foo.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { HEADER = 4096, MAX_FRAME = 128 * 1024 * 1024 };
#define NS UINT64_C(1000000000)
typedef struct {
    _Atomic uint64_t seq;
    uint64_t time_ns;
    uint32_t width, height, stride, age_us;
} Slot;
typedef struct {
    char magic[4];
    uint32_t version, slots, capacity, width, height, stride, pad;
    _Atomic uint64_t seq;
    _Atomic uint32_t latest;
    uint32_t reserved;
    _Atomic uint64_t want_ns, held;
    Slot records[4];
    _Atomic uint64_t submits, superseded, watchdog, copied, ready, wait_ns, wait_max_ns,
                     copy_ns, copy_max_ns, pid;
} Ring;
_Static_assert(sizeof(Slot) == 32 && offsetof(Ring, records) == 64 &&
               offsetof(Ring, seq) == 32 && offsetof(Ring, submits) == 192 &&
               offsetof(Ring, pid) == 264, "SFBR layout");

typedef struct {
    Ring *ring;
    size_t length, capacity;
    uint32_t slots, version;
    int writable, fd;
} Reader;
typedef struct {
    unsigned char *pixels;
    uint32_t w, h, stride, age_us;
    uint64_t seq, time_ns;
} Frame;
typedef struct {
    const char *format, *file;
    uint64_t frames, after;
    unsigned timeout_ms, fresh_ms, fps, seconds;
    int has_after;
} Options;

static volatile sig_atomic_t stop;
static void request_stop(int sig) { (void)sig; stop = 1; }
static void fail(const char *message) {
    perror(message);
    exit(1);
}
static void invalid(const char *message) {
    fprintf(stderr, "simfb: %s\n", message);
    exit(2);
}
static uint64_t clock_ns(clockid_t id) {
    struct timespec t;
    if (clock_gettime(id, &t)) fail("clock");
    return (uint64_t)t.tv_sec * NS + t.tv_nsec;
}
static struct timespec duration(uint64_t ns) {
    return (struct timespec){ (time_t)(ns / NS), (long)(ns % NS) };
}
static uint64_t number(const char *s, uint64_t min, uint64_t max) {
    char *end;
    errno = 0;
    unsigned long long value = strtoull(s, &end, 10);
    if (errno || *s < '0' || *s > '9' || *end || value < min || value > max)
        invalid("invalid number or dimension");
    return value;
}

static int publish(const char *name, uint32_t w, uint32_t h) {
    const size_t bytes = (size_t)w * h * 4;
    if (bytes > MAX_FRAME) invalid("frame too large");
    const size_t capacity = (bytes + 4095) & ~(size_t)4095;
    const size_t len = HEADER + capacity * 3;
    unsigned char *input = malloc(bytes);
    if (!input) fail("input buffer");
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) fail("shm_open");
    int err = posix_fallocate(fd, 0, len);
    if (err) {
        shm_unlink(name);
        errno = err;
        fail("allocate ring");
    }
    Ring *r = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (r == MAP_FAILED) {
        shm_unlink(name);
        fail("mmap");
    }
    r->version = 2;
    r->slots = 3;
    r->capacity = capacity;
    r->width = w;
    r->height = h;
    r->stride = 4 * w;
    atomic_store(&r->pid, getpid());
    memcpy(r->magic, "SFBR", 4);
    int status = 0;
    for (uint64_t seq = 1; ; ++seq) {
        // Do not invalidate a slot until a complete new frame has arrived.
        size_t got = fread(input, 1, bytes, stdin);
        if (got != bytes) {
            if (got || ferror(stdin)) {
                fprintf(stderr, "incomplete BGRA frame\n");
                status = 1;
            }
            break;
        }
        atomic_fetch_add(&r->submits, 1);
        unsigned i = seq % 3;
        Slot *s = &r->records[i];
        uint64_t start = clock_ns(CLOCK_MONOTONIC);
        atomic_store(&s->seq, 0);
        memcpy((unsigned char *)r + HEADER + i * capacity, input, bytes);
        uint64_t elapsed = clock_ns(CLOCK_MONOTONIC) - start;
        s->time_ns = clock_ns(CLOCK_REALTIME);
        s->width = w;
        s->height = h;
        s->stride = w * 4;
        s->age_us = elapsed / 1000;
        atomic_fetch_add(&r->copy_ns, elapsed);
        if (elapsed > atomic_load(&r->copy_max_ns)) atomic_store(&r->copy_max_ns, elapsed);
        atomic_fetch_add(&r->copied, 1);
        atomic_store(&s->seq, seq);
        atomic_store(&r->latest, i);
        atomic_store(&r->seq, seq);
        syscall(SYS_futex, &r->seq, FUTEX_WAKE, INT32_MAX, NULL, NULL, 0);
    }
    free(input);
    munmap(r, len);
    // Keep the last complete frames available until the owner unlinks it.
    return status;
}

static Reader open_ring(const char *path, int advertise) {
    // A device's /dev/shm link can point into $XDG_RUNTIME_DIR. Resolve it,
    // then refuse another symlink at open time. Never write to another uid's
    // ring, and never advertise on an unvalidated header.
    char *resolved = realpath(path, NULL);
    if (!resolved) fail("resolve ring");
    int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = advertise ? open(resolved, O_RDWR | flags) : -1;
    int writable = fd >= 0;
    if (!writable) fd = open(resolved, O_RDONLY | flags);
    free(resolved);
    if (fd < 0) fail("open ring");
    struct stat st;
    if (fstat(fd, &st)) fail("stat ring");
    if (!S_ISREG(st.st_mode) || st.st_size < HEADER || st.st_size > HEADER + 4 * MAX_FRAME)
        invalid("invalid SFBR file size");
    writable = writable && st.st_uid == geteuid() && st.st_nlink == 1;
    Ring *r = mmap(NULL, st.st_size, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, fd, 0);
    if (r == MAP_FAILED) fail("mmap");
    Reader reader = {r, st.st_size, r->capacity, r->slots, r->version, writable, fd};
    if (memcmp(r->magic, "SFBR", 4) || reader.version < 1 || reader.version > 3 ||
        reader.slots < 2 || reader.slots > 4 || !reader.capacity || reader.capacity > MAX_FRAME ||
        HEADER + reader.slots * reader.capacity > reader.length)
        invalid("invalid SFBR header");
    return reader;
}

static void info(const Reader *reader) {
    const Ring *r = reader->ring;
    printf("{\"version\":%u,\"slots\":%u,\"capacity\":%zu,\"width\":%u,\"height\":%u,"
           "\"stride\":%u,\"seq\":%" PRIu64 ",\"latest\":%u,\"held\":%" PRIu64
           ",\"want_ns\":%" PRIu64 ",\"pid\":%" PRIu64 ",\"submits\":%" PRIu64
           ",\"copied\":%" PRIu64 ",\"superseded\":%" PRIu64 ",\"watchdog\":%" PRIu64
           ",\"ready\":%" PRIu64 ",\"wait_ns\":%" PRIu64 ",\"wait_max_ns\":%" PRIu64
           ",\"copy_ns\":%" PRIu64 ",\"copy_max_ns\":%" PRIu64 "}\n",
           reader->version, reader->slots, reader->capacity, r->width, r->height, r->stride,
           atomic_load(&r->seq), atomic_load(&r->latest), atomic_load(&r->held),
           atomic_load(&r->want_ns), atomic_load(&r->pid), atomic_load(&r->submits),
           atomic_load(&r->copied), atomic_load(&r->superseded), atomic_load(&r->watchdog),
           atomic_load(&r->ready), atomic_load(&r->wait_ns), atomic_load(&r->wait_max_ns),
           atomic_load(&r->copy_ns), atomic_load(&r->copy_max_ns));
}

static void advertise(const Reader *reader) {
    if (!reader->writable) return;
    _Atomic uint64_t *until = &reader->ring->want_ns;
    uint64_t previous = atomic_load(until), target = clock_ns(CLOCK_REALTIME) + 3 * NS;
    // A slow reader must not shorten another reader's request.
    while (target > previous && !atomic_compare_exchange_weak(until, &previous, target)) {}
}

// Wait on the low 32 bits of the shared sequence counter. An old ring has
// no wakeups, so poll it briefly. Refresh interest even on an idle screen.
static int wait_change(const Reader *reader, uint64_t seq, uint64_t deadline) {
    const Ring *r = reader->ring;
    while (!stop && atomic_load(&r->seq) == seq) {
        uint64_t now = clock_ns(CLOCK_MONOTONIC);
        if (now >= deadline) return 0;
        struct stat st;
        if (fstat(reader->fd, &st) || !st.st_nlink || (size_t)st.st_size != reader->length) return 0;
        advertise(reader);
        uint64_t span = deadline - now;
        if (span > NS) span = NS;
        struct timespec timeout = duration(span);
        if (reader->version >= 2) {
            long rc = syscall(SYS_futex, &r->seq, FUTEX_WAIT, (uint32_t)seq, &timeout, NULL, 0);
            if (rc == 0 || errno == EINTR || errno == EAGAIN || errno == ETIMEDOUT) continue;
        }
        if (span > 4000000) timeout = duration(4000000);
        nanosleep(&timeout, NULL);
    }
    return !stop;
}

// A live display can change slots during the copy. Both the before and
// after sequence checks must agree, even when the publisher trims a page.
static int read_frame(const Reader *reader, Frame *out, uint64_t after, int oldest) {
    const Ring *r = reader->ring;
    for (int attempt = 0; attempt < 12; ++attempt) {
        uint64_t seq = atomic_load(&r->seq);
        unsigned i = atomic_load(&r->latest);
        if (!seq || i >= reader->slots || seq <= after) return 0;
        if (oldest) {
            for (unsigned j = 0; j < reader->slots; ++j) {
                uint64_t candidate = atomic_load(&r->records[j].seq);
                if (candidate > after && candidate < seq) {
                    seq = candidate;
                    i = j;
                }
            }
        }
        const Slot *s = &r->records[i];
        if (atomic_load(&s->seq) != seq) continue;
        size_t w = s->width, h = s->height, stride = s->stride;
        uint64_t time_ns = s->time_ns;
        uint32_t age = s->age_us;
        if (!w || !h || w > 16384 || h > 16384 || w * 4 > stride || h * stride > reader->capacity)
            return 0;
        const unsigned char *src = (const unsigned char *)r + HEADER + i * reader->capacity;
        if (stride == w * 4) memcpy(out->pixels, src, h * stride);
        else for (size_t y = 0; y < h; ++y)
            memcpy(out->pixels + y * w * 4, src + y * stride, w * 4);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load(&s->seq) != seq) continue;
        out->w = w;
        out->h = h;
        out->stride = stride;
        out->seq = seq;
        out->time_ns = time_ns;
        out->age_us = age;
        return 1;
    }
    return 0;
}

static int is_format(const Options *opts, const char *name) {
    return !strcmp(opts->format, name);
}

// Publish an output file only after the encoder has flushed and exited
// successfully. A concurrent writer must never lose its destination.
static char *pending_output;

static void discard_output(void) {
    if (!pending_output) return;
    if (unlink(pending_output) && errno != ENOENT) perror("discard output");
    free(pending_output);
    pending_output = NULL;
}

static int stage_output(const char *file) {
    struct stat st;
    if (lstat(file, &st) == 0) {
        errno = EEXIST;
        fail("create output");
    }
    if (errno != ENOENT) fail("create output");
    if (atexit(discard_output)) invalid("cannot register output cleanup");
    char *name;
    if (asprintf(&name, "%s.partial.XXXXXX", file) < 0) fail("output filename");
    int fd = mkostemp(name, O_CLOEXEC);
    if (fd < 0) fail("create output");
    pending_output = name;
    return fd;
}

static int publish_output(const char *file) {
    struct stat st;
    if (!pending_output || stat(pending_output, &st) || !S_ISREG(st.st_mode) || !st.st_size) {
        fprintf(stderr, "simfb: encoder produced no output\n");
        return 1;
    }
    if (renameat2(AT_FDCWD, pending_output, AT_FDCWD, file, RENAME_NOREPLACE)) {
        perror("publish output");
        return 1;
    }
    free(pending_output);
    pending_output = NULL;
    return 0;
}

// Use a single encoder for a stream. No shell and no subsequent child
// lookup by PID: the pipe and direct waitpid own its entire lifecycle.
static FILE *encoder(const Options *opts, const Frame *frame, pid_t *child) {
    int output = opts->file ? stage_output(opts->file) : STDOUT_FILENO;
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC)) fail("encoder pipe");
    char size[32], fps[16];
    snprintf(size, sizeof size, "%ux%u", frame->w, frame->h);
    snprintf(fps, sizeof fps, "%u", opts->fps);
    *child = fork();
    if (*child < 0) fail("fork");
    if (!*child) {
        if (dup2(pipefd[0], STDIN_FILENO) < 0 || dup2(output, STDOUT_FILENO) < 0) _exit(127);
        if (pipefd[0] > STDOUT_FILENO) close(pipefd[0]);
        if (pipefd[1] > STDOUT_FILENO) close(pipefd[1]);
        if (output > STDOUT_FILENO) close(output);
        signal(SIGPIPE, SIG_DFL);
        char *argv[54] = {"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                          "-f", "rawvideo", "-pix_fmt", "bgra", "-s", size, "-framerate", fps,
                          "-i", "pipe:0", "-an", "-threads", "1", "-c:v", NULL};
        unsigned n = 0;
        while (argv[n]) ++n;
        if (is_format(opts, "png") || is_format(opts, "tiff") || is_format(opts, "bmp") || is_format(opts, "gif")) {
            argv[n++] = (char *)opts->format;
            argv[n++] = "-f"; argv[n++] = is_format(opts, "gif") ? "gif" : "image2pipe";
        } else if (is_format(opts, "mjpeg") || is_format(opts, "multipart")) {
            argv[n++] = "mjpeg";
            argv[n++] = "-q:v"; argv[n++] = "3";
            argv[n++] = "-f";
            if (is_format(opts, "multipart")) {
                // Device Hub's stream.mjpeg body (boundary=frame).
                argv[n++] = "mpjpeg";
                argv[n++] = "-boundary_tag"; argv[n++] = "frame";
            } else {
                argv[n++] = "mjpeg";
            }
        } else {
            argv[n++] = "libx264";
            argv[n++] = "-preset"; argv[n++] = "ultrafast";
            argv[n++] = "-tune"; argv[n++] = "zerolatency";
            argv[n++] = "-vf"; argv[n++] = "pad=ceil(iw/2)*2:ceil(ih/2)*2";
            argv[n++] = "-pix_fmt"; argv[n++] = "yuv420p";
            if (is_format(opts, "mp4")) {
                argv[n++] = "-movflags"; argv[n++] = "frag_keyframe+empty_moov";
                argv[n++] = "-f"; argv[n++] = "mp4";
            } else {
                argv[n++] = "-f"; argv[n++] = "h264";
            }
        }
        argv[n++] = "pipe:1";
        argv[n] = NULL;
        execvp(argv[0], argv);
        perror("ffmpeg");
        _exit(127);
    }
    close(pipefd[0]);
    if (output != STDOUT_FILENO) close(output);
    FILE *out = fdopen(pipefd[1], "wb");
    if (!out) fail("fdopen");
    return out;
}

static int emit_frame(FILE *out, const Frame *frame, int rgb) {
    size_t count = (size_t)frame->w * frame->h;
    if (rgb) {
        // The upstream fbring capture format, little-endian time and size.
        if (fwrite(&frame->time_ns, 8, 1, out) != 1 || fwrite(&frame->w, 4, 1, out) != 1 ||
            fwrite(&frame->h, 4, 1, out) != 1) return 0;
        for (size_t i = 0; i < count; ++i) {
            const unsigned char *p = frame->pixels + 4 * i;
            unsigned char b = p[0], g = p[1], r = p[2];
            frame->pixels[3 * i] = r;
            frame->pixels[3 * i + 1] = g;
            frame->pixels[3 * i + 2] = b;
        }
    }
    return fwrite(frame->pixels, rgb ? 3 : 4, count, out) == count && !fflush(out);
}

static int consume(const Reader *reader, const Options *opts) {
    const Ring *r = reader->ring;
    Frame frame = { .pixels = malloc(reader->capacity) };
    if (!frame.pixels) fail("frame buffer");
    const int rgb = is_format(opts, "fbring");
    const int encoded = !rgb && !is_format(opts, "bgra");
    const uint64_t initial = atomic_load(&r->seq);
    advertise(reader);
    if (opts->fresh_ms || atomic_load(&r->held)) {
        unsigned ms = opts->fresh_ms ? opts->fresh_ms : 250;
        wait_change(reader, initial, clock_ns(CLOCK_MONOTONIC) + ms * UINT64_C(1000000));
    }
    uint64_t after = opts->after, displayed = 0, dropped = 0;
    uint64_t start = clock_ns(CLOCK_MONOTONIC);
    uint64_t end = opts->seconds ? start + opts->seconds * NS : UINT64_MAX;
    uint64_t timeout = opts->timeout_ms * UINT64_C(1000000);
    int status = 0;
    FILE *out = stdout;
    pid_t child = 0;
    unsigned w = 0, h = 0;
    while (!stop && (!opts->frames || displayed < opts->frames)) {
        uint64_t now = clock_ns(CLOCK_MONOTONIC);
        if (now >= end) break;
        struct stat st;
        if (fstat(reader->fd, &st) || !st.st_nlink || (size_t)st.st_size != reader->length) {
            fprintf(stderr, "simfb: ring replaced or resized\n");
            status = 1;
            break;
        }
        advertise(reader);
        if (encoded && displayed) {
            // Fixed-rate encoder input, including a repeated image when the
            // producer is idle. Raw streams below emit each changed seq once.
            uint64_t due = start + displayed * NS / opts->fps;
            if (due >= end) break;
            if (now < due) {
                struct timespec ts = duration(due);
                while (!stop && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
            }
            if (stop) break;
            if (atomic_load(&r->seq) > after && !read_frame(reader, &frame, after, 0)) {
                status = 1;
                break;
            }
        } else {
            uint64_t deadline = now + timeout;
            if (deadline > end) deadline = end;
            uint64_t observed;
            while ((observed = atomic_load(&r->seq)) <= after &&
                   wait_change(reader, observed, deadline)) {}
            if (observed <= after) {
                if (!stop && (!displayed || (opts->frames && displayed < opts->frames))) {
                    fprintf(stderr, "simfb: timed out waiting for a frame\n");
                    status = 1;
                }
                break;
            }
            if (!read_frame(reader, &frame, after, opts->has_after || displayed > 0)) {
                fprintf(stderr, "no stable frame\n");
                status = 1;
                break;
            }
        }
        if (!displayed) {
            w = frame.w;
            h = frame.h;
            if (encoded) out = encoder(opts, &frame, &child);
            else if (opts->file) {
                out = fdopen(stage_output(opts->file), "wb");
                if (!out) fail("open frame output");
            }
        } else if (!rgb && (w != frame.w || h != frame.h)) {
            fprintf(stderr, "simfb: frame size changed\n");
            status = 1;
            break;
        }
        if ((displayed || opts->has_after) && frame.seq > after && frame.seq - after > 1)
            dropped += frame.seq - after - 1;
        after = frame.seq;
        if (!emit_frame(out, &frame, rgb)) {
            if (!stop) status = 1;
            break;
        }
        ++displayed;
    }
    if (child) {
        if (fclose(out)) status = 1;
        int code = 0;
        pid_t rc;
        do rc = waitpid(child, &code, 0); while (rc < 0 && errno == EINTR);
        if (rc < 0 || !WIFEXITED(code) || WEXITSTATUS(code)) status = 1;
    }
    if (!child && out != stdout && fclose(out)) status = 1;
    if (!status && opts->file) status = publish_output(opts->file);
    if (displayed)
        fprintf(stderr, "%ux%u BGRA seq=%" PRIu64 " time_ns=%" PRIu64
                " age_us=%u fresh=%s frames=%" PRIu64 " dropped=%" PRIu64 "\n",
                frame.w, frame.h, frame.seq, frame.time_ns, frame.age_us,
                frame.seq > initial ? "true" : "false", displayed, dropped);
    free(frame.pixels);
    return status;
}

static int usage(void) {
    fprintf(stderr, "simfb publish /NAME WIDTH HEIGHT < frames.bgra\n"
            "simfb info PATH | simfb snapshot PATH [--fresh MS] [--format bgra|png|jpeg|tiff|bmp|gif|fbring] [--output FILE]\n"
            "simfb stream PATH [--format bgra|fbring|h264|mjpeg|multipart|mp4] [--after SEQ] [--timeout MS]\n"
            "simfb record PATH OUT.mp4 [--fps N] [--frames N | --secs N]\n"
            "Streams also accept --frames N, --secs N and --fps N for encoders.\n");
    return 2;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--help")) { usage(); return 0; }
    if (argc == 5 && !strcmp(argv[1], "publish"))
        return publish(argv[2], number(argv[3], 1, 16384), number(argv[4], 1, 16384));
    if (argc < 3) return usage();
    int inspect = !strcmp(argv[1], "info"), record = !strcmp(argv[1], "record");
    int stream = record || !strcmp(argv[1], "stream");
    if ((!stream && !inspect && strcmp(argv[1], "snapshot")) || (record && argc < 4) ||
        (inspect && argc != 3)) return usage();
    Options opts = {.format = record ? "mp4" : "bgra", .file = record ? argv[3] : NULL,
                    .frames = stream ? 0 : 1, .timeout_ms = stream ? 5000 : 0,
                    .fps = 30};
    for (int i = record ? 4 : 3; i < argc; i += 2) {
        if (i + 1 >= argc) return usage();
        const char *key = argv[i], *value = argv[i + 1];
        if (!strcmp(key, "--format") && !record) opts.format = value;
        else if (!strcmp(key, "--output") && !stream && !opts.file) opts.file = value;
        else if (!strcmp(key, "--fresh") && !stream) opts.fresh_ms = number(value, 1, 60000);
        else if (!strcmp(key, "--frames") && stream) opts.frames = number(value, 1, 10000000);
        else if (!strcmp(key, "--secs") && stream) opts.seconds = number(value, 1, 86400);
        else if (!strcmp(key, "--fps") && stream) opts.fps = number(value, 1, 240);
        else if (!strcmp(key, "--after") && stream) {
            opts.after = number(value, 0, UINT64_MAX);
            opts.has_after = 1;
        } else if (!strcmp(key, "--timeout") && stream) opts.timeout_ms = number(value, 1, 60000);
        else return usage();
    }
    if (is_format(&opts, "jpeg") && !stream) opts.format = "mjpeg";
    if (!is_format(&opts, "bgra") && !is_format(&opts, "fbring") && !is_format(&opts, "mjpeg")
        && !(stream && (is_format(&opts, "h264") || is_format(&opts, "mp4") || is_format(&opts, "multipart")))
        && !(!stream && (is_format(&opts, "png") || is_format(&opts, "bmp") ||
                        is_format(&opts, "gif") || is_format(&opts, "tiff")))) return usage();
    Reader reader = open_ring(argv[2], !inspect);
    int status = 0;
    if (inspect) info(&reader);
    else {
        signal(SIGINT, request_stop);
        signal(SIGTERM, request_stop);
        signal(SIGPIPE, SIG_IGN);
        status = consume(&reader, &opts);
    }
    close(reader.fd);
    munmap(reader.ring, reader.length);
    return status;
}
