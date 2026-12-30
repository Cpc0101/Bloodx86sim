// Freestanding LP64 Darwin ABI tests. Exercise the same virtual nodes
// through a path, an open descriptor and the raw BSD trap.
typedef unsigned int u32;
typedef unsigned long word;
extern int statfs(const char *, void *), fstatfs(int, void *), getfsstat(void *, int, int);
extern int stat(const char *, void *), fstat(int, void *), close(int), unlink(const char *);
extern int open(const char *, int, ...), mkstemp(char *), read(int, void *, word);
extern int setattrlist(const char *, void *, void *, word, word);
extern int getattrlist(const char *, void *, void *, word, word);
extern int fsetattrlist(int, void *, void *, word, word);
extern int fgetattrlist(int, void *, void *, word, word);
extern int *__error(void);
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

static int raw_statfs(const char *path, void *out) {
    register word a __asm__("x0") = (word)path;
    register word b __asm__("x1") = (word)out;
    register word nr __asm__("x16") = 345;
    __asm__ volatile ("svc #0x80" : "+r"(a) : "r"(b), "r"(nr) : "cc", "memory");
    return (int)a;
}

int main(void) {
    u32 v[2 * 542 + 1];
    v[542] = 12345;
    CHECK(getfsstat(0, 0, 2) == 2);
    CHECK(getfsstat(v, 2168, 2) == 1 && v[542] == 12345);
    CHECK(v[16] == 0x4001 && ((char *)v)[88] == '/');
    CHECK(getfsstat(v, sizeof v, 2) == 2 && v[542 + 16] == 0x4000);
    CHECK(!raw_statfs("/tmp", v) && v[16] == 0x4000);
    CHECK(statfs("/missing", v) < 0 && *__error() == 2);
    CHECK(fstatfs(250, v) < 0 && *__error() == 9);
    CHECK(open("/", 2) < 0 && *__error() == 21);
    int dir = open("/", 0x100000);
    CHECK(dir >= 3 && !fstat(dir, v) && (v[1] & 0170000) == 0040000);
    CHECK(!fstatfs(dir, v) && v[16] == 0x4001);
    CHECK(read(dir, v, 4) < 0 && *__error() == 21);
    CHECK(!close(dir));
    char path[] = "/tmp/metadata.XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 3 && !statfs(path, v) && v[16] == 0x4000);
    word before = ((word *)v)[2];
    u32 attr[] = {5, 0x400 | 0x4000 | 0x20000 | 0x400000, 0, 0, 0, 0};
    // Modification time, Finder info, mode, attrreference, empty ACL.
    u32 values[26] = {101, 0, 999999999, 0, 1234};
    values[12] = 0640;
    values[13] = 8;
    values[14] = 44;
    values[15] = 0x012cc16d;
    values[24] = 0xffffffff;
    CHECK(!setattrlist(path, attr, values, sizeof values, 0));
    CHECK(!fstat(fd, v) && (v[1] & 0777) == 0640 && v[12] == 101 && v[14] == 999999999);
    CHECK(!fgetattrlist(fd, attr, v, sizeof v, 0));
    CHECK(v[0] == 108 && v[1] == 101 && v[5] == 1234 && v[13] == 0640);
    CHECK(v[14] == 8 && v[15] == 44 && v[16] == 0x012cc16d && v[25] == 0xffffffff);
    // A malformed ACL after the mode or a bad timestamp must roll back
    // the entire operation. Truncated output must not touch its buffer.
    values[12] = 0755;
    values[13] = 0xfffffffc;
    CHECK(fsetattrlist(fd, attr, values, sizeof values, 0) < 0 && *__error() == 22);
    values[13] = 8;
    CHECK(setattrlist(path, attr, values, sizeof values - 1, 0) < 0);
    values[2] = 1000000000;
    CHECK(fsetattrlist(fd, attr, values, sizeof values, 0) < 0);
    v[0] = 12345;
    CHECK(getattrlist(path, attr, v, 100, 0) < 0 && v[0] == 12345);
    CHECK(!stat(path, v) && (v[1] & 0777) == 0640 && v[14] == 999999999);
    CHECK(!unlink(path));
    CHECK(getattrlist(path, attr, v, sizeof v, 0) < 0 && *__error() == 2);
    CHECK(!fgetattrlist(fd, attr, v, sizeof v, 0) && v[13] == 0640);
    CHECK(!fstatfs(fd, v) && ((word *)v)[2] == before);
    CHECK(!close(fd));
    return 0;
}
