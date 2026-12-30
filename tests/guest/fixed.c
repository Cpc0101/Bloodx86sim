// Cross-page self-modifying guest code, including replacement at the same
// virtual address. All executable permissions are guest-side only.
typedef unsigned long word;
extern void *mmap(void *, word, int, int, int, long);
extern int mprotect(void *, word, int), munmap(void *, word);
extern void sys_icache_invalidate(void *, word);
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)
#define PAGE 16384
#define MAP(a, n, prot) mmap((void *)(a), n, prot, 0x1012, -1, 0)
#define BAD ((void *)-1)

int main(int argc, char **argv) {
    void *base = (void *)0x2f8000000UL;
    CHECK(MAP(0x100000000UL, PAGE, 3) == BAD);
    CHECK(MAP(0x2f8000004UL, PAGE, 3) == BAD);
    CHECK(MAP(0x7ffffc000UL, 2*PAGE, 3) == BAD);
    CHECK(MAP(base, PAGE, 7) == BAD);
    if (argc == 2 && argv[1][0] == 'c') {
        CHECK(MAP(0x180000000UL, PAGE, 3) == BAD);
        CHECK(mprotect((void *)0x180000000UL, PAGE, 3) < 0);
        CHECK(munmap((void *)0x180000000UL, PAGE) < 0);
    }
    CHECK(MAP(base, PAGE, 3) == base);
    CHECK(MAP(0x310000000UL, 256UL << 20, 0) == BAD);
    unsigned *code = (unsigned *)((char *)base + 4092);
    int (*fn)(void) = (int (*)(void))code;
    code[0] = 0x52800020; // mov w0,#1
    for (int i = 1; i <= 9; ++i) code[i] = 0x11000400; // add w0,w0,#1
    code[10] = 0xd65f03c0;
    CHECK(!mprotect(base, PAGE, 5));
    for (int i = 0; i < 24; ++i) CHECK(fn() == 10);
    CHECK(!mprotect(base, PAGE, 3));
    code[2] = 0x52800540; // mov w0,#42
    CHECK(!mprotect(base, PAGE, 5));
    sys_icache_invalidate(code + 2, 4);
    CHECK(fn() == 49);
    CHECK(MAP(base, PAGE, 3) == base && !code[0] && !code[2]);
    code[0] = 0x528000e0;
    code[1] = 0xd65f03c0;
    CHECK(!mprotect(base, PAGE, 5) && fn() == 7);
    CHECK(!munmap(base, PAGE));
    CHECK(mprotect(base, PAGE, 3) < 0);
    CHECK(MAP(0x310000000UL, 256UL << 20, 0) != BAD);
    CHECK(MAP(base, PAGE, 3) == BAD);
    CHECK(!munmap((void *)0x310000000UL, 256UL << 20));
    CHECK(MAP(base, PAGE, 3) == base && !code[0]);
    return 0;
}
