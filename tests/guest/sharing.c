// SDK-free exercise of object lifetime and rights. The mapped bytes must
// never be written to the real host path passed on the command line.
typedef unsigned long u64;
extern int open(const char *, int, ...), close(int), unlink(const char *), dup(int);
extern long pwrite(int, const void *, u64, long), pread(int, void *, u64, long);
extern int ftruncate(int, long), munmap(void *, u64), mprotect(void *, u64, int);
extern void *mmap(void *, u64, int, int, int, long);
extern int mach_make_memory_entry_64(unsigned, u64 *, u64, unsigned, unsigned *, unsigned);
extern int mach_vm_map(unsigned, u64 *, u64, u64, unsigned, unsigned, u64, int, int, int, int);
extern int mach_port_deallocate(unsigned, unsigned);
extern unsigned mach_task_self_;

enum { PAGE = 16384, RW = 3, RX = 5 };
int main(int argc, char **argv) {
    if (argc != 2 || open(argv[1], 0) >= 0 || open("/etc/passwd", 0) >= 0) return 1;
    int f = open(argv[1], 0x602, 0600), read = open(argv[1], 0), g = dup(f);
    if (f < 3 || read < 3 || g < 3 || close(f) || unlink(argv[1])) return 2;
    if (ftruncate(g, PAGE) || pwrite(g, "abc", 3, 0) != 3 || pwrite(read, "x", 1, 0) != -1) return 3;
    char *src = mmap(0, PAGE, RW, 1, g, 0), *ro = mmap(0, PAGE, 1, 1, read, 0);
    char *private = mmap(0, PAGE, RW, 2, read, 0), c;
    if (src == (void *)-1 || ro == (void *)-1 || private == (void *)-1) return 4;
    if (mprotect(ro, PAGE, RW) != -1 || mprotect(src, PAGE, RX) != -1) return 5;
    src[0] = 'X';
    if (pread(read, &c, 1, 0) != 1 || c != 'X' || ro[0] != 'X' || private[0] != 'a') return 6;
    if (ftruncate(g, 0) || ro[0] != 0 || ftruncate(g, PAGE)) return 7;
    if (close(read) || close(g)) return 8;
    src[0] = 't';
    if (ro[0] != 't') return 9;
    unsigned task = mach_task_self_, entry = 0;
    u64 size = PAGE, target = 0, other = 0;
    if (mach_make_memory_entry_64(task, &size, (u64)src, 1, &entry, 0)) return 10;
    if (!mach_vm_map(task, &target, size, 0, 1, entry, 0, 0, RW, RW, 2)) return 11;
    if (mach_vm_map(task, &target, size, 0, 1, entry, 0, 0, 1, 1, 2)) return 12;
    if (mach_port_deallocate(task, entry) || !mach_vm_map(task, &other, size, 0, 1, entry, 0, 0, 1, 1, 2)) return 13;
    src[0] = 'u';
    if (*(char *)target != 'u' || !mprotect((void *)target, PAGE, RW)) return 14;
    if (munmap(src, PAGE) || munmap(ro, PAGE) || *(char *)target != 'u') return 15;
    char *clean = mmap(src, PAGE, RW, 0x1012, -1, 0);
    if (clean != src || clean[0] != 0 || *(char *)target != 'u') return 16;
    if (mmap((void *)0x100000000UL, PAGE, RW, 0x1012, -1, 0) != (void *)-1) return 17;
    return munmap((void *)target, PAGE) || munmap(private, PAGE) || munmap(clean, PAGE);
}
