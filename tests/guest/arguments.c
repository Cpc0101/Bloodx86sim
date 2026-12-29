typedef unsigned long usize;
static int output(const char *s) {
    usize n = 0;
    while (s[n]) ++n;
    register usize fd __asm("x0") = 1;
    register const char *p __asm("x1") = s;
    register usize length __asm("x2") = n;
    register int nr __asm("x16") = 4;
    __asm volatile("svc #0x80" : "+r"(fd) : "r"(p), "r"(nr), "r"(length) : "memory", "cc");
    return fd == n;
}
int main(int argc, char **argv, char **envp, char **apple) {
    if (argc != 3 || !argv || argv[argc] || !envp || !apple) return 30;
    if (!output(argv[1]) || !output(argv[2])) return 31;
    if (!output(apple[0])) return 32;
    return 0;
}
