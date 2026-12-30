// End-to-end transfer through distinct simulated Mach namespaces. Kernel
// error codes are checked before reusing the same rights on a retry.
typedef unsigned port;
struct desc { port name; unsigned pad; unsigned short reserved; unsigned char disposition, type; };
struct msg { unsigned bits, size; port remote, local, voucher; unsigned id, count; struct desc d[3]; unsigned padding[4]; };
extern port mach_task_self_;
extern int mach_port_allocate(port, int, port *), mach_port_destroy(port, port);
extern int mach_port_insert_right(port, port, port, int), mach_port_mod_refs(port, port, int, int);
extern int mach_port_request_notification(port, port, int, unsigned, port, int, port *);
extern int mach_port_get_refs(port, port, int, unsigned *);
extern int mach_port_deallocate(port, port), mach_port_type(port, port, unsigned *);
extern int mach_port_extract_right(port, port, int, port *, int *);
extern int task_for_pid(port, int, port *), task_name_for_pid(port, int, port *), pid_for_task(port, int *);
extern int mach_msg(struct msg *, int, unsigned, unsigned, port, unsigned, port);
extern int getpid(void), fork(void), waitpid(int, int *, int), kill(int, int), pause(void);
extern void _exit(int);
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#define SELF mach_task_self_
#define ALLOC(p) CHECK(!mach_port_allocate(SELF, 1, &(p)))
#define ASK(q, id, sync) CHECK(!mach_port_request_notification(SELF, q, id, sync, notify, 21, &prev) && !prev)
static int send(struct msg *m) { return mach_msg(m, 0x11, m->size, 0, 0, 10, 0); }
static int read_msg(port p, struct msg *m) { return mach_msg(m, 0x102, 0, sizeof *m, p, 1500, 0); }

static int child(int parent, port server, int mode) {
    port task, name, server_send, recv, p;
    int type = 0, pid;
    CHECK(!task_for_pid(SELF, parent, &task) && !pid_for_task(task, &pid) && pid == parent);
    CHECK(!task_name_for_pid(SELF, parent, &name));
    CHECK(mach_port_extract_right(name, server, 20, &server_send, &type));
    CHECK(mach_port_extract_right(task, server, 19, &server_send, &type));
    CHECK(!mach_port_extract_right(task, server, 20, &server_send, &type) && type == 17);
    ALLOC(recv);
    ALLOC(p);
    struct msg m = {0x80001513, 52, server_send, recv, 0, 100, 2,
                    {{p, 0, 0, 20, 0}, {0x777777, 0, 0, 20, 0}}};
    CHECK(send(&m) == 0x1000000a);
    m.count = 1;
    CHECK(!send(&m));
    CHECK(!read_msg(recv, &m) && m.id == 101 && m.d[0].disposition == 17 && m.d[1].disposition == 16);
    unsigned bits;
    CHECK(!mach_port_type(SELF, m.d[0].name, &bits) && bits == (1u << 16));
    CHECK(!mach_port_type(SELF, m.d[1].name, &bits) && bits == (1u << 17));
    m = (struct msg){19, 24, server_send, 0, 0, 102};
    CHECK(!send(&m));
    if (mode) pause();
    return 0;
}

static int round_trip(int mode) {
    port notify, server, lonely, backup, prev, task;
    ALLOC(notify);
    ALLOC(server);
    ALLOC(lonely);
    ALLOC(backup);
    ASK(lonely, 70, 1);
    ASK(backup, 69, 0);
    int parent = getpid(), pid = fork();
    if (!pid) _exit(child(parent, server, mode));
    CHECK(pid > 0 && !task_for_pid(SELF, pid, &task));
    ASK(task, 72, 0);
    struct msg m;
    CHECK(!read_msg(server, &m) && m.id == 100 && m.count == 1 && m.d[0].disposition == 17);
    CHECK(m.bits == 0x80001112 && m.remote && m.local == server);
    port dead = m.d[0].name;
    ASK(dead, 72, 0);
    m = (struct msg){0x80000012, 52, m.remote, 0, 0, 101, 2,
                    {{lonely, 0, 0, 20, 0}, {backup, 0, 0, 16, 0}}};
    CHECK(!send(&m));
    CHECK(send(&m) != 0);
    CHECK(!read_msg(server, &m) && m.id == 102);
    if (mode) CHECK(!kill(pid, 9));
    unsigned found = 0, flags;
    for (int i = 0; i < 4; ++i) {
        CHECK(!read_msg(notify, &m));
        unsigned body = m.d[0].pad;
        if (m.id == 70 && body == 1) found |= 1;
        if (m.id == 69 && m.d[0].name == backup && m.d[0].disposition == 16) found |= 2;
        if (m.id == 72 && body == task) found |= 4;
        if (m.id == 72 && body == dead) found |= 8;
    }
    CHECK(found == 15);
    CHECK(!mach_port_type(SELF, dead, &flags) && flags == 1u << 20);
    CHECK(!mach_port_type(SELF, backup, &flags) && flags == 1u << 17);
    int st = -1;
    CHECK(waitpid(pid, &st, 0) == pid && st == (mode ? 9 : 0));
    CHECK(task_for_pid(SELF, pid, &prev));
    CHECK(!mach_port_destroy(SELF, notify) && !mach_port_destroy(SELF, server));
    CHECK(!mach_port_destroy(SELF, lonely) && !mach_port_destroy(SELF, backup));
    CHECK(!mach_port_destroy(SELF, dead) && !mach_port_destroy(SELF, task));
    return 0;
}

int main(int argc, char **argv) {
    port p, q, task;
    CHECK(task_for_pid(SELF, 1, &p) && task_for_pid(SELF, -1, &p));
    CHECK(!task_for_pid(SELF, getpid(), &task) && task == SELF);
    ALLOC(p);
    ALLOC(q);
    struct msg m = {0x80000014, 52, p, 0, 0, 200, 2, {{q, 0, 0, 16, 0}, {q, 0, 0, 16, 0}}};
    CHECK(send(&m) == 0x1000000a);
    m.d[0].disposition = 20;
    m.d[1].name = 0x222222;
    CHECK(send(&m) == 0x1000000a);
    m.d[1].name = q;
    CHECK(!send(&m) && !read_msg(p, &m));
    CHECK(m.d[0].name == m.d[1].name && m.d[0].disposition == 17 && m.d[1].disposition == 16);
    CHECK(!mach_port_destroy(SELF, m.d[0].name));
    // A receive-size probe must not expose a copy of the right. Retry
    // with enough space, then discard a second probe with its destination.
    ALLOC(q);
    unsigned refs;
    m = (struct msg){0x80000014, 40, p, 0, 0, 201, 1, {{q, 0, 0, 20, 0}}};
    struct msg result = {0};
    CHECK(!send(&m));
    CHECK(mach_msg(&result, 0x106, 0, 24, p, 0, 0) == 0x10004004 && result.size == 40);
    CHECK(!mach_port_get_refs(SELF, q, 0, &refs) && refs == 0);
    CHECK(!read_msg(p, &result) && result.d[0].name == q && result.id == 201);
    CHECK(!mach_port_get_refs(SELF, q, 0, &refs) && refs == 1);
    CHECK(!send(&m));
    CHECK(mach_msg(&result, 0x106, 0, 24, p, 0, 0) == 0x10004004);
    CHECK(!mach_port_destroy(SELF, p));
    CHECK(!mach_port_get_refs(SELF, q, 0, &refs) && refs == 1);
    CHECK(!mach_port_destroy(SELF, q));
    if (argc > 1 && argv[1][0] == 'l') return 0;
    for (int i = 0; i < 12; ++i) {
        int result = round_trip(i & 1);
        if (result) return result;
    }
    return 0;
}
