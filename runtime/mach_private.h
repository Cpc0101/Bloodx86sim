#ifndef BX_MACH_PRIVATE_H
#define BX_MACH_PRIVATE_H
#include "port_space.h"

// A finite, task-local Mach IPC space. Port names are monotonically
// allocated and never used as host FDs, kernel ports or host addresses.
enum {
    PORTS = 512, QUEUE_LIMIT = 1024, VOUCHER_LIMIT = 256, MESSAGE_LIMIT = 1 << 20, TASK_LIMIT = 64 << 20,
    OOL_LIMIT = 32, HOST_PORT = 0x100,
    SEND = 1, RECEIVE = 2, SEND_TIMEOUT = 0x10, RECEIVE_TIMEOUT = 0x100,
    SEND_INTERRUPTED = 0x10000007, RECEIVE_INTERRUPTED = 0x10004005,
    SEND_INVALID_DATA = 0x10000002, SEND_INVALID_DEST = 0x10000003,
    SEND_TIMED_OUT = 0x10000004, SEND_INVALID_REPLY = 0x10000009,
    SEND_INVALID_RIGHT = 0x1000000a, SEND_INVALID_MEMORY = 0x1000000c,
    SEND_TOO_LARGE = 0x1000000e, RECEIVE_INVALID_NAME = 0x10004002,
    RECEIVE_TIMED_OUT = 0x10004003, RECEIVE_TOO_LARGE = 0x10004004,
    RECEIVE_PORT_DIED = 0x10004009, RECEIVE_INVALID_DATA = 0x10004008,
    MOVE_RECEIVE = 16, MOVE_SEND = 17, MOVE_SEND_ONCE = 18, COPY_SEND = 19, MAKE_SEND = 20, MAKE_SEND_ONCE = 21,
    PORT_DELETED = 65, SEND_POSSIBLE = 66, PORT_DESTROYED = 69, NO_SENDERS = 70,
    SEND_ONCE = 71, DEAD_NAME = 72
};
#define COMPLEX UINT32_C(0x80000000)

struct header {
    uint32_t bits, size, remote, local, voucher, id;
};
struct ool {
    uint64_t addr;
    uint8_t deallocate, copy, pad, type;
    uint32_t bytes;
};
struct port_descriptor {
    uint32_t name, pad;
    uint16_t reserved;
    uint8_t disposition, type;
};
_Static_assert(sizeof(struct port_descriptor) == 12, "Darwin Mach port descriptor ABI");
_Static_assert(sizeof(struct header) == 24 && sizeof(struct ool) == 16, "Darwin Mach message ABI");

struct bx_message {
    struct bx_message *next;
    size_t cost;
    uint64_t seq;
    unsigned packet, member;
    uint32_t count, restore;
    struct header header;
    uint8_t bytes[];
};
struct port {
    uint32_t name, refs, once, limit, queued;
    bool receive, voucher, guarded, immovable;
    bool held, possible, armed, remote;
    uint64_t object;
    uint32_t makes, watch, nosenders, sync, backup;
    uint64_t guard;
    uint32_t length, inflight;
    uint8_t data[VOUCHER_LIMIT];
    struct bx_message *head, *tail;
};
struct bx_ipc {
    struct port ports[PORTS];
    size_t memory;
};

static inline bool live(const struct port *q) {
    return q->receive || q->remote || q->held || q->voucher;
}
struct port *bx_ipc_find(struct bx_task *, uint32_t);
struct port *bx_ipc_reserve(struct bx_task *);
void bx_ipc_append(struct bx_task *, struct port *, struct bx_message *);
bool bx_ipc_publish(struct bx_task *, struct port *, bool);
int bx_ipc_identity(struct bx_process *, enum call, const uint64_t *);
int bx_ipc_transfer(struct bx_process *, uint64_t, struct header, uint32_t, uint32_t);
int bx_ipc_import(struct bx_task *, struct bx_message *, bool);
int bx_ipc_pull(struct bx_task *, struct port *);
#endif
