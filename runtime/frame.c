// The launcher's only guest-writable host file is an explicitly
// named display ring. Create it anonymously and link it once, without replace.
#define _GNU_SOURCE
#include "storage.h"
#include "sfbr.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int bx_frame_begin(struct bx_process *p, char **env) {
    const char *name = bx_env(env, "BLOODX86SIM_FRAME_RING");
    if (!name) return 0;
    const char *path = bx_env(env, "X86SIM_A64_GENV_SIMFB_RING");
    struct bx_storage *s = p->task->fs;
    if (name[0] != '/' || !name[1] || name[1] == '.' ||
        strlen(name + 1) > 255 || strspn(name + 1, "abcdefghijklmnopqrstuvwxyz"
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != strlen(name + 1) ||
        !path || strncmp(path, BX_SIMFB_DIR, sizeof(BX_SIMFB_DIR) - 1) ||
        strcmp(path + sizeof(BX_SIMFB_DIR) - 1, name)) {
        fputs("blood arm64host: expected a frame ring /NAME\n", stderr);
        return -1;
    }
    char *stage;
    if (asprintf(&stage, "%s.%u", path, bx_pid(p)) < 0) return -1;
    s->frame_target = path;
    s->frame_stage = stage;
    return 0;
}

int bx_frame_publish(struct bx_storage *s, struct bx_backing *o, uint64_t size) {
    Ring h;
    if (!o->frame || o->published || size != o->capacity || size < HEADER ||
        pread(o->fd, &h, sizeof h, 0) != sizeof h ||
        memcmp(h.magic, "SFBR", 4) || h.version < 1 || h.version > 3 ||
        h.slots < 2 || h.slots > 4 || !h.capacity || (h.capacity & (BX_PAGE - 1)) ||
        h.capacity > MAX_FRAME || HEADER + (uint64_t)h.slots * h.capacity != size) return 22;
    int dir = open("/dev/shm", O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) return 13;
    // Use only the launcher-selected leaf, never either guest rename string.
    const char *leaf = s->frame_target + sizeof(BX_SIMFB_DIR);
    int rc = linkat(o->fd, "", dir, leaf, AT_EMPTY_PATH) ? (errno == EEXIST ? 17 : 5) : 0;
    close(dir);
    if (!rc) o->published = true;
    return rc;
}

// simfb uses this private SVC to wake readers on the low word of seq.
// There is no pass-through of syscall numbers, addresses or futex operations.
int64_t bx_frame_wake(struct bx_process *p) {
    uint64_t *x = p->cpu.x, addr = bx_strip(x[0]);
    struct bx_storage *s = p->task->fs;
    if (x[8] != 202 || x[1] != FUTEX_WAKE || x[2] > INT32_MAX) return -ENOSYS;
    if (!s->pages || addr < p->heap || addr >= p->heap_end ||
        addr % BX_PAGE != offsetof(Ring, seq) || !bx_access(p, addr, 4, BX_R)) return -EFAULT;
    struct bx_page page = s->pages[(addr - p->heap) / BX_PAGE];
    if (!page.object || !page.object->published || page.offset) return -EPERM;
    long rc = syscall(SYS_futex, p->ram + addr, FUTEX_WAKE, (int)x[2], NULL, NULL, 0);
    return rc < 0 ? -errno : rc;
}
