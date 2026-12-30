#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void bx_stats(struct bx_process *p) {
    x64_jit_EngineStats stats;
    if (bloodx86_engine_stats(p->engine, &stats) != 1) return;
    x64_jit_CatalogStats catalog = {0};
    bloodx86_engine_catalog_stats(p->engine, &catalog);
    fprintf(stderr, "{\"instructions\":%" PRIu64 ",\"jit_compiles\":%" PRIu64
        ",\"aot_hits\":%" PRIu64 ",\"jit_hits\":%" PRIu64 ",\"interpreted\":%" PRIu64
        ",\"chained\":%" PRIu64 ",\"code_bytes\":%" PRIu64
        ",\"shards\":%" PRIu64 ",\"shards_rejected\":%" PRIu64 ",\"shard_bytes\":%" PRIu64
        ",\"submitted\":%" PRIu64 ",\"published\":%" PRIu64
        ",\"parallel_batches\":%" PRIu64 ",\"parallel_blocks\":%" PRIu64
        ",\"idle_trims\":%" PRIu64 ",\"measured_trims\":%" PRIu64 ",\"reclaimed_bytes\":%" PRIu64 "}\n",
        p->cpu.insn_count, stats.jit_compiles, stats.aot_hits, stats.jit_hits,
        stats.interp_blocks, stats.chained_blocks, stats.code_bytes_used,
        catalog.mapped, catalog.rejected, catalog.bytes,
        p->metrics.submitted, p->metrics.published, p->metrics.batches, p->metrics.parallel,
        p->idle.trims, p->idle.measured, p->idle.reclaimed);
}

static int replace_profile(const struct bx_profile *prof) {
    char *tmp = NULL;
    if (asprintf(&tmp, "%s.tmp.XXXXXX", prof->path) < 0) return -1;
    int rc = -1;
    int fd = mkstemp(tmp);
    if (fd < 0) goto out;
    const uint8_t *data = (const uint8_t *)prof->samples;
    size_t bytes = prof->used * sizeof(uint64_t);
    while (bytes) {
        ssize_t n = write(fd, data, bytes);
        if (n == -1 && errno == EINTR) continue;
        if (n <= 0) break;
        bytes -= n;
        data += n;
    }
    if (close(fd) == 0 && !bytes) rc = rename(tmp, prof->path);
    if (rc) unlink(tmp);
out:
    free(tmp);
    return rc;
}

int bx_profile_open(struct bx_profile *prof, const char *path, uint64_t key,
                    const struct stat *image, const char *cache) {
    if (!path) return 0;
    struct stat old, aot;
    if (!stat(path, &old)) {
        if (!S_ISREG(old.st_mode) ||
            (image->st_dev == old.st_dev && image->st_ino == old.st_ino) ||
            (cache && !stat(cache, &aot) && aot.st_dev == old.st_dev && aot.st_ino == old.st_ino))
            return -1;
    } else if (errno != ENOENT) return -1;
    prof->samples = malloc(BX_MAX_SAMPLES * sizeof(uint64_t));
    if (!prof->samples) return -1;
    prof->path = path;
    prof->samples[prof->used++] = key;
    return 0;
}

bool bx_profile_merge(struct bx_profile *prof) {
    uint64_t counts = bloodx86_profile_merge(prof->counts, (uint8_t *)(prof->samples + 1),
                                            (prof->used - 1) * sizeof(uint64_t));
    if (!counts) {
        prof->failed = true;
        return false;
    }
    prof->counts = counts;
    prof->used = 1; // Keep the original key.
    return true;
}

void bx_profile_discard(struct bx_profile *prof) {
    if (prof->counts)
        bloodx86_profile_finish(prof->counts, (uint8_t *)prof->samples, 0);
    free(prof->samples);
}

int bx_profile_close(struct bx_profile *prof) {
    if (!prof->failed && prof->counts && bx_profile_merge(prof)) {
        size_t bytes = bloodx86_profile_finish(prof->counts, (uint8_t *)(prof->samples + 1),
                                              (BX_MAX_SAMPLES - 1) * sizeof(uint64_t));
        prof->counts = 0;
        prof->used = 1 + bytes / sizeof(uint64_t);
        if (!bytes) prof->failed = true;
    }
    int rc = 0;
    if (prof->failed) { errno = EIO; rc = -1; }
    else if (prof->used > 1) rc = replace_profile(prof);
    bx_profile_discard(prof);
    return rc;
}

// Read only the manifest here. The Blood dispatcher validates each shard
// against the executable pages it actually sees, including library slides.
int bx_catalog(struct bx_process *p, const char *directory, uint64_t *key, const char *profile) {
    int dir = open(directory, O_DIRECTORY | O_CLOEXEC | O_RDONLY);
    if (dir < 0) return -1;
    int fd = openat(dir, "manifest.json", O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_RDONLY);
    close(dir);
    if (fd < 0) return -1;
    struct stat st, old;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 32 << 20 ||
        (profile && stat(profile, &old) == 0 &&
         old.st_dev == st.st_dev && old.st_ino == st.st_ino)) {
        close(fd);
        return -1;
    }
    uint8_t *json = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (json == MAP_FAILED) return -1;
    uint64_t count = bloodx86_engine_catalog(p->engine, (const uint8_t *)directory,
                                            strlen(directory), json, st.st_size);
    munmap(json, st.st_size);
    x64_jit_CatalogStats stats;
    if (!count || bloodx86_engine_catalog_stats(p->engine, &stats) != 1) return -1;
    *key = stats.identity;
    return 0;
}
