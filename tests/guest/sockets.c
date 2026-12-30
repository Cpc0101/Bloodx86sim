// Freestanding LP64 Darwin ABI. Only the emulator's in-task loopback
// routes are used. No external DNS, sockets or server are required.
typedef unsigned long word;
typedef unsigned int u32;
typedef unsigned char byte;
struct address { byte len, family, port[2], ip[4], pad[8]; };
struct pollfd { int fd; short events, result; };
struct event {
    word id;
    short filter;
    unsigned short flags;
    u32 notes;
    long data;
    word cookie, ext[2];
};
extern int unlink(const char *);
extern int kqueue(void), kevent64(int, const struct event *, int, struct event *, int, int, const void *);
extern int socket(int, int, int), socketpair(int, int, int, int *);
extern int bind(int, void *, u32), listen(int, int), connect(int, void *, u32);
extern int accept(int, void *, u32 *), shutdown(int, int), close(int), dup(int);
extern int getsockname(int, void *, u32 *), getpeername(int, void *, u32 *);
extern int setsockopt(int, int, int, const void *, u32), getsockopt(int, int, int, void *, u32 *);
extern int poll(struct pollfd *, u32, int), fcntl(int, int, ...), *__error(void);
extern long read(int, void *, word), write(int, const void *, word);
extern long send(int, const void *, word, int), recv(int, void *, word, int);
extern long sendto(int, const void *, word, int, void *, u32);
extern long recvfrom(int, void *, word, int, void *, u32 *);
extern int pthread_create(word *, const void *, void *(*)(void *), void *);
extern int pthread_join(word, void **), memcmp(const void *, const void *, word);
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

static void *worker(void *arg) {
    int fd = *(int *)arg;
    char buf[8];
    if (read(fd, buf, sizeof buf) != 4 || memcmp(buf, "ping", 4)) return (void *)1;
    if (write(fd, "pong", 4) != 4 || shutdown(fd, 1)) return (void *)2;
    return 0;
}

int main(void) {
    int q = kqueue();
    CHECK(q >= 3);
    int pair[2];
    CHECK(!socketpair(1, 1, 0, pair));
    struct event watch = {pair[0], -1, 1, 0, 0, 0xabc}, event;
    CHECK(!kevent64(q, &watch, 1, 0, 0, 0, 0));
    char buf[32];
    CHECK(recv(pair[0], buf, 1, 0x80) < 0 && *__error() == 35);
    word tid;
    CHECK(!pthread_create(&tid, 0, worker, &pair[1]));
    CHECK(write(pair[0], "ping", 4) == 4);
    CHECK(read(pair[0], buf, sizeof buf) == 4 && !memcmp(buf, "pong", 4));
    CHECK(!read(pair[0], buf, 1));
    void *result;
    CHECK(!pthread_join(tid, &result) && !result);
    CHECK(!close(pair[1]));
    int one = 1;
    CHECK(!setsockopt(pair[0], 0xffff, 0x1022, &one, 4));
    CHECK(write(pair[0], "x", 1) < 0 && *__error() == 32);
    CHECK(!close(pair[0]));
    // The next socket reuses the same descriptor, without a stale EOF.
    int server = socket(2, 1, 6);
    CHECK(server == pair[0]);
    struct pollfd f = {server, 1, 0};
    CHECK(!poll(&f, 1, 0) && !f.result);
    struct address local = {16, 2, {0, 0}, {127, 0, 0, 1}};
    u32 size = sizeof local;
    CHECK(!bind(server, &local, size) && !listen(server, 4));
    CHECK(!getsockname(server, &local, &size) && size == 16 && local.port[0]);
    CHECK(!fcntl(server, 4, 4));
    CHECK(accept(server, 0, 0) < 0 && *__error() == 35);
    int client = socket(2, 1, 0);
    CHECK(client >= 3 && !connect(client, &local, size));
    CHECK(poll(&f, 1, 0) == 1 && f.result == 1);
    CHECK(!kevent64(q, 0, 0, &event, 1, 1, 0));
    watch.cookie = 0xdef;
    CHECK(kevent64(q, &watch, 1, &event, 1, 1, 0) == 1 && event.cookie == 0xdef);
    CHECK(event.data == 1 && !(event.flags & 0x8000));
    struct address from, peer;
    int conn = accept(server, &from, &size);
    CHECK(conn >= 3 && !getpeername(client, &peer, &size));
    CHECK(!memcmp(&local, &peer, 16));
    CHECK(!getsockname(client, &peer, &size) && !memcmp(&peer, &from, 16));
    CHECK(send(client, "ab", 2, 0) == 2 && send(client, "cd", 2, 0) == 2);
    CHECK(recv(conn, buf, 3, 2) == 3 && !memcmp(buf, "abc", 3));
    CHECK(recv(conn, buf, 1, 0) == 1 && *buf == 'a');
    CHECK(read(conn, buf, sizeof buf) == 3 && !memcmp(buf, "bcd", 3));
    int alias = dup(conn);
    CHECK(alias >= 3 && !close(conn));
    CHECK(!shutdown(client, 1) && !read(alias, buf, 1));
    CHECK(write(alias, "y", 1) == 1 && read(client, buf, 1) == 1 && *buf == 'y');
    CHECK(!close(alias) && !close(server) && !close(client));

    struct { byte n, family; char path[104]; } address = {0, 1, "/tmp/guest.socket"}, name;
    int listener = socket(1, 1, 0), local_client = socket(1, 1, 0);
    CHECK(listener >= 3 && local_client >= 3 && !bind(listener, &address, sizeof address));
    CHECK(bind(local_client, &address, sizeof address) < 0 && *__error() == 48);
    CHECK(!listen(listener, 2) && !connect(local_client, &address, sizeof address));
    u32 len = sizeof name;
    CHECK(!getpeername(local_client, &name, &len) && name.family == 1 && len == 19);
    CHECK(!memcmp(name.path, address.path, len-2));
    CHECK(!unlink(address.path));
    int other = accept(listener, 0, 0);
    CHECK(other >= 3 && write(other, "S", 1) == 1 && read(local_client, buf, 1) == 1 && *buf == 'S');
    CHECK(!close(other) && !close(listener) && !close(local_client));

    int a = socket(2, 2, 17), b = socket(2, 2, 0);
    CHECK(a >= 3 && b >= 3);
    CHECK(!bind(a, &local, 16));
    CHECK(sendto(b, "12345", 5, 0, &local, 16) == 5);
    CHECK(sendto(b, "z", 1, 0, &local, 16) == 1);
    CHECK(recvfrom(a, buf, 2, 0, &from, &size) == 2 && !memcmp(buf, "12", 2));
    CHECK(recv(a, buf, sizeof buf, 0) == 1 && *buf == 'z');
    CHECK(sendto(a, "ok", 2, 0, &from, 16) == 2 && read(b, buf, 4) == 2 && !memcmp(buf, "ok", 2));
    CHECK(sendto(a, 0, 0, 0, &from, 16) == 0 && !recv(b, buf, sizeof buf, 0));
    CHECK(!connect(b, &local, 16) && write(b, "q", 1) == 1 && read(a, buf, 4) == 1 && *buf == 'q');
    CHECK(recv(a, buf, 1, 0x80) < 0 && *__error() == 35);
    // Non-loopback destinations are unreachable, not forwarded.
    struct address external = {16, 2, {0, 80}, {192, 0, 2, 1}};
    CHECK(sendto(a, "x", 1, 0, &external, 16) < 0 && *__error() == 51);
    CHECK(!close(a) && !close(b));
    int bad = socket(2, 1, 0);
    CHECK(connect(bad, &external, 16) < 0 && *__error() == 51);
    CHECK(connect(bad, &local, 16) < 0 && *__error() == 61);
    CHECK(!close(bad) && !close(q));
    // Repeated close with pending clients must drain the queue,
    // detach peers, and release the ephemeral port and socket budget.
    for (int i = 0; i < 600; ++i) {
        int srv = socket(2, 1, 0), c = socket(2, 1, 0);
        CHECK(srv >= 3 && c >= 3 && !bind(srv, &local, 16) && !listen(srv, 2));
        CHECK(!connect(c, &local, 16) && write(c, "x", 1) == 1);
        CHECK(!close(srv) && !read(c, buf, 1) && !close(c));
    }
    return 0;
}
