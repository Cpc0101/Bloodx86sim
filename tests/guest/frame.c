// SDK-free ARM64 producer. Follow simfb's open(temp), map, close, initialize,
// rename, then publish in place and wake Linux readers via its private SVC.
#include "../../runtime/sfbr.h"
extern const char *getenv(const char *);
extern int getpid(void), open(const char *, int, ...), close(int), ftruncate(int, long);
extern int rename(const char *, const char *), unlink(const char *), *__error(void);
extern int snprintf(char *, unsigned long, const char *, ...);
extern long read(int, void *, unsigned long), write(int, const void *, unsigned long);
extern void *mmap(void *, unsigned long, int, int, int, long);
extern unsigned long clock_gettime_nsec_np(int);
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)
enum { W = 192, H = 96, STRIDE = W*4 + 16, CAP = (H*STRIDE+4095)&~4095, SIZE = HEADER + 3*CAP };

static long wake(void *ptr, long op) {
    register long addr __asm__("x0") = (long)ptr;
    register long what __asm__("x1") = op;
    register long count __asm__("x2") = 0x7fffffff;
    register long nr __asm__("x8") = 202;
    __asm__ volatile ("svc #0xfffe" : "+r"(addr) : "r"(what), "r"(count), "r"(nr) : "memory");
    return addr;
}

int main(int argc, char **argv) {
    char tmp[360];
    const char *target = getenv("SIMFB_RING");
    if (!target) return 2;
    CHECK(snprintf(tmp, sizeof tmp, "%s.%d", target, getpid()) > 0);
    int fd = open(tmp, 0x602, 0644);
    if (fd < 0) return *__error();
    CHECK(ftruncate(fd, 1) < 0 && ftruncate(fd, 1L << 30) < 0);
    CHECK(!ftruncate(fd, SIZE));
    Ring *ring = mmap(0, SIZE, 3, 1, fd, 0);
    CHECK(ring != (void *)-1 && !close(fd));
    CHECK(wake(&ring->seq, 1) < 0 && wake(&ring->seq, 0) < 0);
    CHECK(rename(tmp, "/tmp/something-else") < 0 && rename(tmp, target) < 0);
    if (argc == 2 && argv[1][0] == 'b') return 0;
    ring->magic[0] = 'S'; ring->magic[1] = 'F'; ring->magic[2] = 'B'; ring->magic[3] = 'R';
    ring->version = 3;
    ring->slots = 3;
    ring->capacity = CAP;
    ring->width = W; ring->height = H; ring->stride = STRIDE;
    ring->pid = getpid();
    if (rename(tmp, target)) return *__error();
    CHECK(unlink(target) < 0 && open(target, 0x402) < 0);
    CHECK(wake(&ring->latest, 1) < 0);
    for (unsigned i = 1; i <= 4; i++) {
        unsigned idx = i % 3;
        Slot *slot = ring->records + idx;
        slot->seq = 0;
        unsigned char *dst = (unsigned char *)ring + HEADER + idx * CAP;
        for (unsigned y = 0; y < H; y++) {
            for (unsigned x = 0; x < W; x++) {
                unsigned char *px = dst + y * STRIDE + x * 4;
                px[0] = x; px[1] = y; px[2] = 53 * i; px[3] = 255;
            }
        }
        ring->submits++;
        slot->time_ns = clock_gettime_nsec_np(0);
        slot->width = W; slot->height = H; slot->stride = STRIDE;
        slot->seq = i;
        ring->latest = idx;
        ring->seq = i;
        CHECK(wake(&ring->seq, 1) >= 0);
        if (i == 1 && argc == 2 && argv[1][0] == 'w') {
            char token;
            CHECK(write(1, "!", 1) == 1 && read(0, &token, 1) == 1);
            CHECK(ring->want_ns > 0);
        }
    }
    return 0;
}
