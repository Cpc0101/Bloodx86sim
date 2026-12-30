// Exercise small allocation churn and reuse with many simultaneous objects.
#include "guest.h"
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
extern int posix_memalign(void **, size_t, size_t);
extern size_t malloc_size(void *);
enum { N = 32768 };
static unsigned char *v[N];
extern void memset_pattern4(void *, const void *, size_t), memset_pattern8(void *, const void *, size_t);
extern void memset_pattern16(void *, const void *, size_t);
int main(void) {
    void (*fill[])(void *, const void *, size_t) = {memset_pattern4, memset_pattern8, memset_pattern16};
    unsigned char bytes[288];
    for (unsigned f = 0; f < 3; ++f) {
        fill[f](NULL, NULL, 0);
        for (unsigned n = 0; n < 263; ++n) {
            for (unsigned i = 0; i < sizeof bytes; ++i) bytes[i] = i;
            fill[f](bytes + 3, bytes + 5, n);
            CHECK(bytes[2] == 2 && bytes[n+3] == (unsigned char)(n+3));
            for (unsigned i = 0; i < n; ++i) CHECK(bytes[3+i] == 5 + i % (4u << f));
        }
    }
    for (unsigned i = 0; i < N; ++i) {
        size_t n = i % 211 + 4;
        if (!(i % 113)) CHECK(!posix_memalign((void **)&v[i], 8192, n) && !((uintptr_t)v[i] % 8192));
        else v[i] = calloc(1, n);
        CHECK(v[i] && !v[i][0] && !v[i][n-1]);
        v[i][0] = i;
        v[i][n-1] = i >> 8;
    }
    for (unsigned j = 0; j < N; ++j) {
        unsigned i = (j * 971) % N;
        size_t n = i % 211 + 4;
        CHECK(v[i][0] == (i & 255) && v[i][n-1] == (i >> 8));
        if (!(i % 17)) {
            v[i] = realloc(v[i], n * 3);
            CHECK(v[i] && v[i][0] == (i & 255) && v[i][n-1] == (i >> 8) && malloc_size(v[i]) >= n * 3);
        }
        free(v[i]);
    }
    for (unsigned i = 0; i < N; ++i) {
        size_t n = i % 4096 + 4;
        void *p = calloc(n, 1);
        CHECK(p && !*(unsigned char *)p && !((unsigned char *)p)[n-1]);
        memset(p, 1, n);
        free(p);
    }
    void *p = NULL;
    CHECK(posix_memalign(&p, 24, 42) == 22 && !p);
    CHECK(!posix_memalign(&p, 1 << 16, 1 << 19) && !((uintptr_t)p & 65535));
    free(p);
    return 0;
}
