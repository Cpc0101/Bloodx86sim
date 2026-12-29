extern int puts(const char *);
static int seed = 13;
static int *volatile ptr = &seed;
int leaf_value;

__attribute__((constructor)) static void init(void) {
    leaf_value = *ptr;
    puts("leaf init");
}
__attribute__((destructor)) static void fini(void) { puts("leaf fini"); }
int leaf(int v) { return leaf_value + v; }
