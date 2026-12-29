#ifndef BX_STORAGE_H
#define BX_STORAGE_H
#include "internal.h"

enum { BX_FDS = 256, BX_FILE_LIMIT = 32 << 20, BX_STORAGE_LIMIT = 256 << 20 };
struct bx_backing {
    struct bx_storage *owner;
    int fd;
    unsigned refs;
    uint64_t capacity;
};
struct bx_page {
    struct bx_backing *object;
    uint64_t offset;
};
struct bx_storage {
    struct bx_aio *aio;
    struct bx_file *files[BX_FDS];
    struct bx_node *nodes;
    struct bx_page *pages;
    struct bx_entry *entries;
    uint64_t capacity, inode;
    unsigned node_count, entry_count;
};

struct bx_backing *bx_backing_new(struct bx_storage *, uint64_t);
int bx_backing_grow(struct bx_backing *, uint64_t);
void bx_backing_drop(struct bx_backing *);
void bx_sharing_close(struct bx_storage *);
int bx_file_mapping(struct bx_process *, const uint64_t *, uint64_t *);
struct bx_backing *bx_file_backing(struct bx_process *, int, bool, uint64_t *);
int bx_file_check(struct bx_process *, unsigned, bool);
struct bx_kqueue;
void bx_kqueue_close(struct bx_task *, struct bx_kqueue *);
struct bx_kqueue *bx_kqueue_get(struct bx_process *, uint64_t);
int bx_file_poll(struct bx_process *, unsigned, unsigned, uint64_t *);
int bx_kqueue_open(struct bx_process *, struct bx_kqueue *, uint64_t *);
#endif
