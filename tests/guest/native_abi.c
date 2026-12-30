// A Mach-O entry called twice from the ELF host before main starts.
typedef unsigned long word;
struct pair { word a, b; };
static int calls;
struct pair mix(word a, word b, word c, word d, word e, word f, word g, word h,
                double i, double j, double k, double l, double m, double n, double o, double p) {
    ++calls;
    word sum = a + b + c + d + e + f + g + h;
    word product = a*i + b*j + c*k + d*l + e*m + f*n + g*o + h*p;
    double x = i+j+k+l, y = m+n+o+p;
    __asm__ volatile("fmov d0, %d0\n\tfmov d1, %d1" :: "w"(x), "w"(y) : "v0", "v1");
    return (struct pair){sum, product};
}
int main(int argc, char **argv) {
    return calls == 2 && argc == 2 && argv && argv[1][0] == 'x' ? 0 : 97;
}
