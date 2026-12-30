// The layout is the ARM64 Mach wire format, including NDR and trailer.
typedef unsigned port;
struct message {
    unsigned bits, size, remote, local, voucher, id, data[10];
};
extern port mach_task_self_;
extern int mach_port_allocate(port, int, port *), mach_port_destroy(port, port);
extern int mach_port_insert_right(port, port, port, int), mach_port_mod_refs(port, port, int, int);
extern int mach_port_request_notification(port, port, int, unsigned, port, int, port *);
extern int mach_port_deallocate(port, port), mach_port_type(port, port, unsigned *);
extern int mach_port_get_refs(port, port, int, unsigned *);
extern int mach_port_set_attributes(port, port, int, const unsigned *, unsigned);
extern int mach_msg(struct message *, int, unsigned, unsigned, port, unsigned, port);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
#define SELF mach_task_self_
#define ASK(id, sync, target) mach_port_request_notification(SELF, p, id, sync, target, 21, &prev)

static struct message m;
static int take(port dest) { return mach_msg(&m, 0x102, 0, sizeof m, dest, 0, 0); }
static int event(port dest, unsigned id, unsigned value) {
    if (take(dest) || m.id != id || m.local != dest || m.remote || m.voucher) return 0;
    if (id == 69) return m.size == 40 && m.bits == 0x80001200 && m.data[0] == 1 &&
        m.data[1] == value && m.data[3] == 16u << 16 && m.data[5] == 8;
    if (id == 71) return m.size == 24 && m.data[1] == 8;
    return m.size == 36 && m.bits == 0x1200 && m.data[0] == 0 && m.data[1] == 1 &&
        m.data[2] == value && m.data[3] == 0 && m.data[4] == 8;
}
int main(void) {
    port p, a, b, prev = 42;
    unsigned n;
    CHECK(!mach_port_allocate(SELF, 1, &a));
    CHECK(!mach_port_allocate(SELF, 1, &b));
    CHECK(!mach_port_allocate(SELF, 1, &p));
    CHECK(!mach_port_insert_right(SELF, p, p, 20));
    CHECK(ASK(69, 1, a) && ASK(70, 0, 0x12345678) && ASK(99, 0, a));
    CHECK(!ASK(72, 0, a) && !prev);
    CHECK(!ASK(72, 0, b) && prev == a);
    CHECK(!mach_port_deallocate(SELF, prev) && event(a, 71, 0));
    CHECK(!ASK(72, 0, 0) && prev == b);
    CHECK(!mach_port_deallocate(SELF, prev) && event(b, 71, 0));
    CHECK(!ASK(72, 0, a) && !prev);
    CHECK(!mach_port_mod_refs(SELF, p, 1, -1));
    CHECK(event(a, 72, p) && take(a) == 0x10004003);
    CHECK(!mach_port_type(SELF, p, &n) && n == 1u << 20);
    CHECK(!mach_port_get_refs(SELF, p, 4, &n) && n == 2);
    CHECK(ASK(72, 0, a) && !ASK(72, 1, b) && event(b, 72, p));
    CHECK(!mach_port_mod_refs(SELF, p, 4, -3) && mach_port_type(SELF, p, &n));
    CHECK(!mach_port_allocate(SELF, 1, &p));
    CHECK(!ASK(70, 1, a) && take(a) == 0x10004003);
    CHECK(!mach_port_insert_right(SELF, p, p, 20));
    CHECK(!mach_port_insert_right(SELF, p, p, 19));
    CHECK(!mach_port_deallocate(SELF, p) && take(a) == 0x10004003);
    CHECK(!mach_port_deallocate(SELF, p) && event(a, 70, 1));
    CHECK(!ASK(70, 0, b) && event(b, 70, 1));
    CHECK(!ASK(69, 0, a));
    CHECK(!mach_port_mod_refs(SELF, p, 1, -1));
    CHECK(take(p) == 0x10004002);
    CHECK(event(a, 69, p));
    CHECK(!mach_port_type(SELF, p, &n) && n == 1u << 17);
    CHECK(!mach_port_insert_right(SELF, p, p, 20));
    n = 1;
    CHECK(!mach_port_set_attributes(SELF, p, 1, &n, 1));
    struct message msg = {19, 24, p, 0, 0, 6789};
    CHECK(!mach_msg(&msg, 1, 24, 0, 0, 0, 0));
    CHECK(!ASK(66, 0, a) && take(a) == 0x10004003);
    CHECK(mach_msg(&msg, 0x31, 24, 0, 0, 0, 0) == 0x10000004);
    CHECK(!take(p) && m.id == 6789 && event(a, 66, p));
    CHECK(!ASK(66, 0, a) && !mach_port_mod_refs(SELF, p, 1, -1));
    CHECK(event(a, 72, p));
    CHECK(!mach_port_allocate(SELF, 1, &p));
    CHECK(!ASK(72, 0, a) && !mach_port_destroy(SELF, p) && event(a, 65, p));
    return 0;
}
