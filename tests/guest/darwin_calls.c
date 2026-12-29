extern int getpid(void);
extern int sysctlbyname(const char *, void *, unsigned long *, void *, unsigned long);

int main(void) {
    unsigned long size = 32;
    char os[32];
    if (getpid() != 8765) return 1;
    if (sysctlbyname("kern.osrelease", os, &size, 0, 0)) return 2;
    const char expected[] = "from Darwin";
    if (size != sizeof expected) return 3;
    for (int i = 0; i < (int)size; ++i) if (os[i] != expected[i]) return 4;
    return 0;
}
