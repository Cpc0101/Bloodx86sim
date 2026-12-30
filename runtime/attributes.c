#include "storage.h"
#include <string.h>

// The guest sees a read-only system volume and a task-private data volume.
// These directory descriptors never open or enumerate the host filesystem.
const struct bx_directory *bx_directory_at(unsigned i) {
    static const struct bx_directory dirs[] = {
        {"/", 2, false, 0755}, {"/System", 3, false, 0755}, {"/System/Library", 4, false, 0755},
        {"/usr", 5, false, 0755}, {"/usr/lib", 6, false, 0755}, {"/bin", 7, false, 0755},
        {"/sbin", 8, false, 0755}, {"/System/Volumes", 9, false, 0755},
        {"/System/Volumes/Data", 2, true, 0755}, {"/private", 3, true, 0755},
        {"/private/var", 4, true, 0755}, {"/var", 4, true, 0755}, {"/tmp", 5, true, 0755},
        {"/private/tmp", 5, true, 0755}, {"/private/etc", 6, true, 0755}, {"/etc", 6, true, 0755},
        {"/Library", 7, true, 0755}, {"/Applications", 8, true, 0755}, {"/usr/local", 9, true, 0755},
        {"/var/tmp", 10, true, 0755}, {"/private/var/tmp", 10, true, 0755},
        {"/var/mobile", 11, true, 0700}, {"/var/mobile/Documents", 12, true, 0700},
        {"/var/mobile/Library", 13, true, 0700}, {"/var/mobile/Library/Caches", 14, true, 0700},
        {"/var/mobile/tmp", 15, true, 0700}
    };
    return i < sizeof dirs / sizeof *dirs ? dirs + i : NULL;
}
const struct bx_directory *bx_directory(const char *path) {
    const struct bx_directory *dir;
    for (unsigned i = 0; (dir = bx_directory_at(i)); ++i)
        if (!strcmp(dir->name, path)) return dir;
    return NULL;
}

// Darwin LP64 statfs64. Do not leak Linux mount names or disk capacities.
struct volume {
    uint32_t block_size, io_size;
    uint64_t blocks, free, available, files, unused;
    uint32_t fsid[2], owner, type, flags, subtype;
    char kind[16], mount[1024], device[1024];
    uint32_t reserved[8];
};
_Static_assert(sizeof(struct volume) == 2168, "Darwin statfs64");

static struct volume volume_info(struct bx_storage *s, bool data) {
    struct volume v = {.block_size = BX_PAGE, .io_size = BX_DARWIN_PAGE,
                       .fsid = {data ? 2u : 1u, 0}, .flags = data ? 0x4000 : 0x4001,
                       .kind = "bloodfs"};
    strcpy(v.mount, data ? "/System/Volumes/Data" : "/");
    strcpy(v.device, data ? "guest-data" : "guest-system");
    if (data) {
        v.blocks = BX_STORAGE_LIMIT / BX_PAGE;
        v.free = v.available = (BX_STORAGE_LIMIT - s->capacity) / BX_PAGE;
        v.files = BX_MAX_NODES;
        v.unused = BX_MAX_NODES - s->node_count;
    }
    return v;
}

int bx_volume(struct bx_process *p, uint64_t addr, bool data) {
    if (!bx_access(p, addr, sizeof(struct volume), BX_W)) return 14;
    struct volume v = volume_info(p->task->fs, data);
    memcpy(p->ram + addr, &v, sizeof v);
    return 0;
}

int bx_volumes(struct bx_process *p, uint64_t addr, int32_t size, uint64_t *out) {
    if (size < 0) return 22;
    size_t n = (size_t)size / sizeof(struct volume);
    if (!addr || n > 2) n = 2;
    if (addr) {
        if (!bx_access(p, addr, n * sizeof(struct volume), BX_W)) return 14;
        for (size_t i = 0; i < n; ++i) {
            struct volume v = volume_info(p->task->fs, i != 0);
            memcpy(p->ram + addr + i * sizeof v, &v, sizeof v);
        }
    }
    *out = n;
    return 0;
}

// getattrlist and setattrlist pack common attributes in increasing bit
// order, aligned to 4 bytes. Validate the entire update before committing.
enum { CREATED = 0x200, MODIFIED = 0x400, CHANGED = 0x800, ACCESSED = 0x1000,
       BACKUP = 0x2000, FINDER = 0x4000, OWNER = 0x8000, GROUP = 0x10000,
       MODE = 0x20000, FLAGS = 0x40000, SECURITY = 0x400000,
       FILESEC_MAGIC = 0x012cc16d, FILESEC_BYTES = 44 };

static uint32_t word(const uint8_t *p) {
    uint32_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static int security(uint8_t *ptr, size_t bytes, bool writing) {
    // Only an empty ACL is representable by our in-memory file model.
    // The signed offset starts at the attrreference, not the buffer.
    if (bytes < 8 + FILESEC_BYTES) return 22;
    if (!writing) {
        uint32_t fields[] = {8, FILESEC_BYTES, FILESEC_MAGIC};
        uint32_t count = UINT32_MAX;
        memcpy(ptr, fields, sizeof fields);
        memcpy(ptr + 8 + 36, &count, 4);
        return 0;
    }
    uint32_t off = word(ptr), len = word(ptr + 4);
    if (off < 8 || off > bytes || len < FILESEC_BYTES || len > bytes - off ||
        word(ptr + off) != FILESEC_MAGIC) return 22;
    uint32_t count = word(ptr + off + 36);
    if (count != UINT32_MAX && count != 0) return 45;
    if (word(ptr + off + 40) || memcmp(ptr + off + 4, (uint8_t[32]){0}, 32)) return 45;
    return 0;
}

int bx_attributes(struct bx_process *p, struct bx_attributes *attr, const uint64_t *x, bool writing) {
    uint64_t list = bx_strip(x[1]), data = bx_strip(x[2]), bytes = x[3];
    if (!bx_access(p, list, 24, BX_R)) return 14;
    uint32_t masks[6];
    memcpy(masks, p->ram + list, sizeof masks);
    if (masks[0] != 5 || masks[2] || masks[3] || masks[4] || masks[5] ||
        (masks[1] & ~(0x7fe00 | SECURITY)) || (x[4] & ~UINT64_C(1))) return 22;
    struct bx_attributes pending = *attr;
    uint8_t buf[4 + 5 * 16 + 32 + 4 * 4 + 8 + FILESEC_BYTES] = {0};
    size_t pos = writing ? 0 : 4;
    for (unsigned bit = CREATED; bit <= FLAGS; bit <<= 1) {
        if (!(masks[1] & bit)) continue;
        size_t n = bit <= BACKUP ? 16 : bit == FINDER ? 32 : 4;
        void *field = NULL;
        switch (bit) {
        case CREATED: field = &pending.created; break;
        case MODIFIED: field = &pending.modified; break;
        case CHANGED: field = &pending.changed; break;
        case ACCESSED: field = &pending.accessed; break;
        case BACKUP: field = &pending.backup; break;
        case FINDER: field = pending.finder; break;
        case OWNER: field = &pending.uid; break;
        case GROUP: field = &pending.gid; break;
        case MODE: field = &pending.mode; break;
        case FLAGS: field = &pending.flags; break;
        default: return 22;
        }
        if (writing) {
            if (bytes < pos + n) return 22;
            if (!bx_access(p, data, pos + n, BX_R)) return 14;
            memcpy(field, p->ram + data + pos, n);
            if (bit <= BACKUP && ((struct bx_timestamp *)field)->nsec >= 1000000000) return 22;
            if (bit == MODE && (pending.mode & ~07777u)) return 22;
            if (bit == FLAGS && pending.flags) return 45;
        } else {
            memcpy(buf + pos, field, n);
        }
        pos += n;
    }
    if (masks[1] & SECURITY) {
        if (writing && (bytes < pos || bytes > 65536)) return 22;
        if (writing && !bx_access(p, data, bytes, BX_R)) return 14;
        int err = writing ? security(p->ram + data + pos, bytes - pos, true)
                          : security(buf + pos, sizeof buf - pos, false);
        if (err) return err;
        pos += 8 + FILESEC_BYTES;
    }
    if (writing) {
        *attr = pending;
    } else {
        if (bytes < pos) return 34;
        if (!bx_access(p, data, pos, BX_W)) return 14;
        uint32_t size = pos;
        memcpy(buf, &size, 4);
        memcpy(p->ram + data, buf, pos);
    }
    return 0;
}
