#define _GNU_SOURCE
#include "loader.h"
#include "diagnostics.h"
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// Sample CPU spent executing a guest (including inline compilation). The
// clock runs only across bounded dispatches, so sleeping on a mutex, an
// external debugger or a guest syscall is never charged to the guest PC.
// Fixed limits keep corrupt guest frame chains and long sessions bounded.
enum { SAMPLES = 32768, DEPTH = 32, FRAMES = 65536, TABLE = 2*FRAMES };

struct sample {
    uint64_t nanos;
    unsigned next, depth, stack[DEPTH];
};

struct stream {
    uint64_t total, start, deadline;
    unsigned tid, first, last;
};

struct bx_sampler {
    FILE *file;
    uint64_t interval, frame[FRAMES];
    unsigned hash[TABLE], nframes;
    unsigned active[BX_THREADS], nstreams, used;
    struct stream stream[SAMPLES+1];
    struct sample sample[SAMPLES+1];
    bool truncated;
};

int bx_sampler_open(struct bx_process *p, char **env) {
    const char *path = bx_env(env, "BLOODX86SIM_PROFILER");
    if (!path) return 0;
    unsigned us = 1000;
    const char *period = bx_env(env, "BLOODX86SIM_SAMPLE_US");
    if (period) {
        char *end;
        unsigned long value = strtoul(period, &end, 10);
        if (*end || value < 10 || value > 1000000) {
            fputs("blood arm64host: SAMPLE_US must be in 10..1000000\n", stderr);
            return -1;
        }
        us = value;
    }
    struct bx_sampler *s = calloc(1, sizeof *s);
    if (!s) return -1;
    // Never truncate a Mach-O image, an AOT shard, or a previous capture.
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        perror("blood arm64host: create new profiler output");
        free(s);
        return -1;
    }
    const char *live = p->task->profile->path;
    struct stat a, b;
    if (live && !stat(live, &a) && !fstat(fd, &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        fputs("blood arm64host: profiler and AOT feedback need different files\n", stderr);
        close(fd);
        unlink(path);
        free(s);
        return -1;
    }
    s->file = fdopen(fd, "w");
    if (!s->file) {
        close(fd);
        unlink(path);
        free(s);
        return -1;
    }
    s->interval = (uint64_t)us * 1000;
    p->task->sampler = s;
    return 0;
}

// Zero is always the sentinel. Frame order and IDs are independent of
// host addresses, including the order in which dylibs are symbolized.
static unsigned frame(struct bx_sampler *s, uint64_t pc) {
    unsigned i = ((pc >> 2) * UINT64_C(11400714819323198485)) >> 47;
    while (s->hash[i]) {
        unsigned index = s->hash[i];
        if (s->frame[index] == pc) return index;
        i = (i + 1) & (TABLE-1);
    }
    if (s->nframes == FRAMES-1) { s->truncated = true; return 0; }
    unsigned index = ++s->nframes;
    s->frame[index] = pc;
    return s->hash[i] = index;
}

static unsigned stack_pcs(struct bx_process *p, uint64_t *pcs) {
    unsigned n = 0;
    pcs[n++] = p->cpu.pc;
    uint64_t fp = bx_strip(p->cpu.x[29]);
    while (n < DEPTH && !(fp & 15) && fp >= p->stack && p->stack_size >= 16 &&
           fp-p->stack <= p->stack_size-16 && bx_access(p, fp, 16, BX_R)) {
        uint64_t record[2];
        memcpy(record, p->ram + fp, sizeof record);
        uint64_t lr = bx_strip(record[1]);
        if ((lr & 3) || lr < 4 || !bx_access(p, lr-4, 4, BX_X)) break;
        pcs[n++] = lr-4;
        uint64_t next = bx_strip(record[0]);
        if (next <= fp) break;
        fp = next;
    }
    return n;
}

static void unwind(struct bx_process *p, struct sample *entry) {
    uint64_t pcs[DEPTH];
    entry->depth = stack_pcs(p, pcs);
    for (unsigned i = 0; i < entry->depth; ++i) entry->stack[i] = frame(p->task->sampler, pcs[i]);
}

static uint64_t clock_ns(clockid_t id) {
    struct timespec time;
    if (clock_gettime(id, &time)) return 0;
    return (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

uint64_t bx_sampler_begin(struct bx_process *p) {
    struct bx_sampler *s = p->task->sampler;
    unsigned id = p->port - BX_TASK_PORT;
    struct stream *thread = &s->stream[s->active[p->slot]];
    if (thread->tid == id && thread->start) return thread->start;
    if (s->used == SAMPLES) { s->truncated = true; return 0; }
    if (thread->tid != id) {
        s->active[p->slot] = ++s->nstreams;
        thread = &s->stream[s->nstreams];
        thread->tid = id;
    }
    if (!thread->last || s->sample[thread->last].nanos >= s->interval) {
        unsigned index = ++s->used;
        if (thread->last) s->sample[thread->last].next = index;
        else thread->first = index;
        thread->last = index;
        unwind(p, &s->sample[index]);
    }
    thread->deadline = clock_ns(CLOCK_MONOTONIC) + s->interval - s->sample[thread->last].nanos;
    return thread->start = clock_ns(CLOCK_THREAD_CPUTIME_ID);
}

void bx_sampler_end(struct bx_process *p, uint64_t start) {
    struct bx_sampler *s = p->task->sampler;
    struct stream *thread = &s->stream[s->active[p->slot]];
    // A budget boundary in a single-thread loop does not change the
    // owner or block. Check an inexpensive vDSO clock there, and read
    // CPU time only at a sample boundary or before giving up the gate.
    if (p->cpu.exit_reason == BX_NONE && !p->task->workers && !p->task->debugger &&
        !p->task->timer_due && !p->pending && clock_ns(CLOCK_MONOTONIC) < thread->deadline) return;
    thread->start = 0;
    uint64_t end = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    if (end < start) return;
    thread->total += end - start;
    s->sample[thread->last].nanos += end - start;
}

static void quoted(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', f); fputc(*p, f); }
        else if (*p < 32) fprintf(f, "\\u%04x", *p);
        else if (*p < 128) fputc(*p, f);
        else {
            // Image paths and symbols can contain arbitrary bytes. Keep
            // valid UTF-8, escaping malformed sequences as individual bytes.
            unsigned n = *p < 0xc2 ? 0 : *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : *p <= 0xf4 ? 4 : 0;
            for (unsigned i = 1; i < n; ++i) if ((p[i] & 0xc0) != 0x80) n = 0;
            if (n && ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0) ||
                      (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90))) n = 0;
            if (!n) fprintf(f, "\\u%04x", *p);
            else { fwrite(p, 1, n, f); p += n-1; }
        }
    }
    fputc('"', f);
}

struct symbol { uint64_t address; const char *name; };
struct index {
    struct symbol *items;
    size_t count;
};

static int order(const void *a, const void *b) {
    const struct symbol *left = a, *right = b;
    if (left->address != right->address) return left->address < right->address ? -1 : 1;
    return strcmp(left->name, right->name);
}

static uint32_t read32(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

// Read private section symbols from the immutable, validated Mach-O
// slice still owned by a64_host_main. Do not add them to dyld exports.
// Malformed or stripped symbol data simply leaves the public names.
static void local_symbols(struct bx_process *p, struct index *index, const struct bx_image *im) {
    if (!p->origin) return;
    const uint8_t *data = p->origin->raw + im->info.slice_start;
    size_t limit = im->info.slice_size;
    if (limit < 32) return;
    uint32_t ncmds = read32(data+16);
    size_t offset = 32;
    for (uint32_t i = 0; i < ncmds; ++i) {
        if (limit-offset < 8) return;
        const uint8_t *cmd = data+offset;
        uint32_t size = read32(cmd+4);
        if (size < 8 || size > limit-offset) return;
        offset += size;
        if (read32(cmd) != 2) continue; // LC_SYMTAB
        if (size < 24) return;
        uint32_t sym = read32(cmd+8), count = read32(cmd+12);
        uint32_t str = read32(cmd+16), len = read32(cmd+20);
        if (!count || sym > limit || count > (limit-sym)/16 || count > BX_SYMBOLS ||
            str > limit || len > limit-str) return;
        struct symbol *array = reallocarray(index->items, index->count + count, sizeof *array);
        if (!array) return;
        index->items = array;
        for (unsigned j = 0; j < count; ++j) {
            const uint8_t *entry = data + sym + 16*j;
            uint32_t pos = read32(entry);
            if ((entry[4] & 0xee) != 0x0e || !entry[5] || pos >= len) continue;
            uint64_t pc;
            memcpy(&pc, entry+8, 8);
            if (pc < im->base || pc-im->base >= im->info.span || !bx_access(p, pc, 4, BX_X)) continue;
            const char *name = (const char *)data + str + pos;
            if (!*name || !memchr(name, 0, len-pos > 1024 ? 1024 : len-pos)) continue;
            array[index->count++] = (struct symbol){pc, name};
        }
        return;
    }
}

static const struct symbol *lookup(struct bx_process *p, struct index *index,
                                   struct bx_image *im, uint64_t pc) {
    if (!index->items) {
        index->items = calloc(im->nexports + 1, sizeof(*index->items));
        if (!index->items) return NULL;
        for (unsigned i = 0; i < im->nexports; ++i) {
            struct bx_export *e = &im->exports[i];
            if (e->address >= im->base && !(e->flags & BX_REEXPORT))
                index->items[index->count++] = (struct symbol){e->address, e->name};
        }
        if (im == p->loader->images) local_symbols(p, index, im);
        qsort(index->items, index->count, sizeof(*index->items), order);
    }
    size_t lo = 0, hi = index->count;
    while (lo < hi) {
        size_t mid = lo + (hi-lo)/2;
        if (index->items[mid].address <= pc) lo = mid+1;
        else hi = mid;
    }
    return lo ? &index->items[lo-1] : NULL;
}

static void names(struct bx_process *p, struct bx_sampler *s) {
    FILE *f = s->file;
    struct index indexes[BX_IMAGE_SLOTS] = {0};
    fputs("{\"name\":\"[frame limit]\"}", f);
    for (unsigned i = 1; i <= s->nframes; ++i) {
        uint64_t pc = s->frame[i];
        struct bx_image *im = bx_image_for_pc(p->loader, pc);
        const struct symbol *symbol = im && im->index < BX_IMAGE_SLOTS
            ? lookup(p, &indexes[im->index], im, pc) : NULL;
        const char *path = im ? im->path : NULL;
        const char *base = path ? strrchr(path, '/') : NULL;
        char buf[1024];
        if (symbol) snprintf(buf, sizeof buf, "%s + 0x%" PRIx64, symbol->name, pc-symbol->address);
        else if (path) snprintf(buf, sizeof buf, "%s + 0x%" PRIx64, base ? base+1 : path, pc-im->base);
        else snprintf(buf, sizeof buf, "0x%" PRIx64, pc);
        fputs(",{\"name\":", f);
        quoted(f, buf);
        if (path) { fputs(",\"file\":", f); quoted(f, path); }
        fputc('}', f);
    }
    for (unsigned i = 0; i < BX_IMAGE_SLOTS; ++i) free(indexes[i].items);
}

int bx_sampler_close(struct bx_process *p) {
    struct bx_sampler *s = p->task->sampler;
    if (!s) return 0;
    FILE *f = s->file;
    fputs("{\"$schema\":\"https://www.speedscope.app/file-format-schema.json\","
          "\"exporter\":\"Bloodx86sim\",\"shared\":{\"frames\":[", f);
    names(p, s);
    fputs("]},\"profiles\":[", f);
    for (unsigned id = 1; id <= s->nstreams; ++id) {
        const struct stream *t = &s->stream[id];
        if (id > 1) fputc(',', f);
        fprintf(f, "{\"type\":\"sampled\",\"name\":\"guest thread %u%s\","
                "\"unit\":\"nanoseconds\",\"startValue\":0,\"endValue\":%" PRIu64 ",\"samples\":[",
                t->tid, s->truncated ? " (truncated)" : "", t->total);
        for (unsigned i = t->first; i; i = s->sample[i].next) {
            const struct sample *e = &s->sample[i];
            if (i != t->first) fputc(',', f);
            fputc('[', f);
            for (unsigned j = e->depth; j; --j) fprintf(f, "%u%s", e->stack[j-1], j > 1 ? "," : "");
            fputc(']', f);
        }
        fputs("],\"weights\":[", f);
        for (unsigned i = t->first; i; i = s->sample[i].next)
            fprintf(f, "%s%" PRIu64, i == t->first ? "" : ",", s->sample[i].nanos);
        fputs("]}", f);
    }
    fputs("]}\n", f);
    int failed = ferror(f);
    if (fclose(f)) failed = 1;
    if (failed) fputs("blood arm64host: could not finish CPU profile\n", stderr);
    free(s);
    p->task->sampler = NULL;
    return failed ? -1 : 0;
}

// Called with the task gate held on an ordinary host stack. This does
// not install a signal handler or attempt to inspect native memory.
void bx_guest_images(struct bx_process *p, FILE *f) {
    const struct bx_loader *l = p->loader;
    fputs("=== guest images\n", f);
    for (unsigned i = 0; i < l->count && !ferror(f); ++i) {
        const struct bx_image *im = &l->images[i];
        fprintf(f, "  [%u] %#" PRIx64 " %s ", i, im->base,
                im->cached ? "cache" : i ? "image" : "main");
        quoted(f, im->path ? im->path : "?");
        fputc('\n', f);
    }
}

void bx_guest_stacks(struct bx_process *p, FILE *f) {
    struct index indexes[BX_IMAGE_SLOTS] = {0};
    fputs("=== gbt guest threads\n", f);
    for (unsigned i = 0; i < BX_THREADS && !ferror(f); ++i) {
        struct bx_process *thread = p->task->thread[i];
        if (!thread || thread->finished) continue;
        fprintf(f, "%c thread %u port %u pthread %#" PRIx64 " ", thread == p ? '*' : ' ',
                i, thread->port, thread->tls);
        quoted(f, thread->name);
        fprintf(f, "\n  pc %#" PRIx64 " lr %#" PRIx64 " sp %#" PRIx64 " fp %#" PRIx64 "\n",
                thread->cpu.pc, thread->cpu.x[30], thread->cpu.sp, thread->cpu.x[29]);
        uint64_t pcs[DEPTH];
        unsigned depth = stack_pcs(thread, pcs);
        for (unsigned j = 0; j < depth; ++j) {
            uint64_t pc = pcs[j];
            fprintf(f, "  #%u %#" PRIx64, j, pc);
            struct bx_image *im = bx_image_for_pc(thread->loader, pc);
            if (im && im->index < BX_IMAGE_SLOTS) {
                const struct symbol *symbol = lookup(thread, &indexes[im->index], im, pc);
                fputc(' ', f);
                quoted(f, im->path ? im->path : "?");
                if (symbol) {
                    fputc(' ', f);
                    quoted(f, symbol->name);
                }
                fprintf(f, " + %#" PRIx64, pc - (symbol ? symbol->address : im->base));
            }
            fputc('\n', f);
        }
    }
    for (unsigned i = 0; i < BX_IMAGE_SLOTS; ++i) free(indexes[i].items);
}

int bx_guest_dump(struct bx_process *p) {
    FILE *f = stderr;
    flockfile(f);
    bx_guest_stacks(p, f);
    int status = ferror(f) ? -1 : 0;
    funlockfile(f);
    return status;
}
