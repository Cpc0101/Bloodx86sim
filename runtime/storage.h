#ifndef BX_STORAGE_H
#define BX_STORAGE_H
#include "internal.h"

enum { BX_FDS = 256, BX_MAX_NODES = 256, BX_FILE_LIMIT = 32 << 20, BX_STORAGE_LIMIT = 256 << 20 };
struct bx_directory {
    const char *name;
    uint64_t inode;
    bool data;
    unsigned mode;
};
struct bx_folder {
    struct bx_directory dir;
    struct bx_folder *next;
    unsigned opens;
    bool unlinked;
    char path[];
};
struct bx_xattr {
    struct bx_xattr *next;
    char name[128];
    size_t n;
    uint8_t bytes[];
};
struct bx_timestamp {
    int64_t sec;
    uint64_t nsec;
};
struct bx_attributes {
    struct bx_timestamp created, modified, changed, accessed, backup;
    uint8_t finder[32];
    uint32_t uid, gid, mode, flags;
};
const struct bx_directory *bx_directory(const char *);
const struct bx_directory *bx_directory_at(unsigned);
int bx_volume(struct bx_process *, uint64_t, bool);
int bx_volumes(struct bx_process *, uint64_t, int32_t, uint64_t *);
int bx_attributes(struct bx_process *, struct bx_attributes *, const uint64_t *, bool);
struct bx_backing {
    struct bx_storage *owner;
    int fd;
    unsigned refs;
    bool frame, published;
    uint64_t capacity;
};
struct bx_node {
    struct bx_node *next;
    struct bx_backing *backing;
    char *path;
    uint64_t ino, size;
    unsigned opens, protection;
    struct bx_attributes attr;
    struct bx_xattr *xattrs;
    bool unlinked;
};
void bx_xattr_clear(struct bx_node *);
int bx_xattr(struct bx_process *, struct bx_node *, int, const uint64_t *, uint64_t *);
struct bx_page {
    struct bx_backing *object;
    uint64_t offset;
};
struct bx_socket;
int bx_socket_fd(struct bx_process *, struct bx_socket *);
int bx_socket_unlink(struct bx_storage *, const char *);
void bx_socket_cancel(struct bx_task *, struct bx_socket *);
void bx_socket_close(struct bx_task *, struct bx_socket *);
int bx_socket_poll(struct bx_socket *, unsigned, uint64_t *);
int bx_socket_trap(struct bx_process *, struct bx_socket *, bool, bool, int,
                   const uint64_t *, uint64_t *);
struct bx_stdio {
    unsigned char mode;
    bool eof, error;
    unsigned short saved; // one byte of pushback, plus one
};
struct bx_storage {
    struct bx_stdio streams[BX_FDS];
    const char *frame_target;
    char *frame_stage;
    struct bx_socket *bound;
    unsigned next_port, sockets, queues, umask;
    struct bx_aio *aio;
    struct bx_file *files[BX_FDS];
    bool cloexec[BX_FDS];
    struct bx_node *nodes;
    struct bx_folder *folders;
    struct bx_container *container;
    struct bx_page *pages;
    struct bx_entry *entries;
    uint64_t capacity, inode;
    unsigned node_count, entry_count;
};

int bx_storage_restore(struct bx_storage *, const char *, unsigned, uint64_t, struct bx_node **);
int bx_storage_directory(struct bx_storage *, const char *, unsigned, bool);
int bx_storage_import(struct bx_storage *, const char *, int, uint64_t, struct bx_node **);
int bx_frame_publish(struct bx_storage *, struct bx_backing *, uint64_t);
struct bx_backing *bx_backing_new(struct bx_storage *, uint64_t);
int bx_backing_grow(struct bx_backing *, uint64_t);
void bx_backing_drop(struct bx_backing *);
void bx_sharing_close(struct bx_storage *);
int bx_file_mapping(struct bx_process *, const uint64_t *, uint64_t *);
struct bx_backing *bx_file_backing(struct bx_process *, int, bool, uint64_t *);
int bx_file_check(struct bx_process *, unsigned, bool);
struct bx_kqueue;
void bx_kqueue_forget(struct bx_kqueue *, unsigned);
void bx_kqueue_exit(struct bx_kqueue *, uint32_t, int);
void bx_kqueue_close(struct bx_task *, struct bx_kqueue *);
struct bx_kqueue *bx_kqueue_get(struct bx_process *, uint64_t);
int bx_console_io(struct bx_process *, int, bool, bool, const uint64_t *, uint64_t *);
bool bx_file_periodic(struct bx_process *, uint64_t);
int bx_file_poll(struct bx_process *, unsigned, unsigned, uint64_t *);
int bx_kqueue_open(struct bx_process *, struct bx_kqueue *, uint64_t *);
#endif
