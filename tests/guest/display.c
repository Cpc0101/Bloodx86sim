// A small ARM64 client linked to the unmodified x86Sim SimFramebuffer.
#include "surface.h"
#include "../../runtime/sfbr.h"
extern int usleep(unsigned), setenv(const char *, const char *, int);
extern char *getenv(const char *);
extern long pread(int, void *, size_t, long);
struct size { double w, h; };
struct rect { double x, y, w, h; };
typedef void (^Callback)(Ref, Ref, uint64_t, uint64_t, void *);
extern Ref SFBConnectionCreate(Ref, Ref);
extern bool SFBConnectionConnect(Ref, Ref *);
extern Ref SFBConnectionCopyDisplays(Ref, Ref *);
extern Ref SFBConnectionCopyDisplay(Ref, uint32_t);
extern Ref SFBDisplayGetName(Ref);
extern struct size SFBDisplayGetDeviceSize(Ref);
extern Ref SFBDisplayCreateSwapchain(Ref, unsigned, Ref, Ref *, struct size);
extern bool SFBSwapchainSwapBegin(Ref, uint64_t, Ref *);
extern bool SFBSwapchainSwapAddSurface(Ref, Ref, uint64_t, uint64_t, Ref *, struct rect, struct rect);
extern void SFBSwapchainSwapSetCallback(Ref, void *, void *, Callback);
extern bool SFBSwapchainSwapSubmit(Ref, Ref *);
extern bool SFBSwapchainSwapCancel(Ref, Ref *);
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_signal(void *);
extern long dispatch_semaphore_wait(void *, uint64_t);
extern uint64_t dispatch_time(uint64_t, int64_t);
extern void dispatch_release(void *);
extern long write(int, const void *, size_t);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
enum { WIDTH = 190, HEIGHT = 96 };

// Without a controller (in the isolated Linux VM) wait for completion
// of the actual guest-side frame copy before submitting another surface.
static bool copied(unsigned frame) {
    const char *path = getenv("SIMFB_RING");
    if (!path) return false;
    int fd = -1;
    bool ready = false;
    for (int i = 0; i < 5000; i++) {
        if (fd < 0) fd = open(path, 0);
        uint64_t count;
        if (fd >= 0 && pread(fd, &count, sizeof count, offsetof(Ring, copied)) == sizeof count && count == frame) {
            ready = true;
            break;
        }
        usleep(1000);
    }
    if (fd >= 0) close(fd);
    return ready;
}

int main(int argc, char **argv) {
    bool unattended = argc > 1 && !strcmp(argv[1], "unattended");
    if (unattended) {
        CHECK(!setenv("SIMULATOR_MAINSCREEN_WIDTH", "190", 1));
        CHECK(!setenv("SIMULATOR_MAINSCREEN_HEIGHT", "96", 1));
        CHECK(!setenv("SIMFB_HZ", "0", 1));
        CHECK(!setenv("SIMFB_LAZY_MS", "0", 1));
        CHECK(!setenv("SIMFB_RING_IDLE_MS", "0", 1));
    }
    Ref c = SFBConnectionCreate(NULL, NULL);
    CHECK(c && SFBConnectionConnect(c, NULL));
    Ref list = SFBConnectionCopyDisplays(c, NULL);
    Ref d = SFBConnectionCopyDisplay(c, 1);
    CHECK(d && CFArrayGetCount(list) && CFArrayGetValueAtIndex(list, 0) == d);
    CHECK(CFEqual(SFBDisplayGetName(d), BX_STRING("LCD")));
    struct size size = SFBDisplayGetDeviceSize(d);
    CHECK(size.w == WIDTH && size.h == HEIGHT);
    Ref sc = SFBDisplayCreateSwapchain(d, 0, NULL, NULL, size);
    CHECK(sc);
    CFRelease(list);
    CFRelease(d);
    CFRelease(c);
    Ref keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfacePixelFormat};
    Ref values[] = {CFNumberCreate(NULL, 9, &(int){WIDTH}), CFNumberCreate(NULL, 9, &(int){HEIGHT}),
                    CFNumberCreate(NULL, 9, &(int){0x42475241})};
    Ref props = CFDictionaryCreate(NULL, keys, values, 3, kCFTypeDictionaryKeyCallBacks,
                                  kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 3; ++i) CFRelease(values[i]);
    struct rect r = {0, 0, WIDTH, HEIGHT};
    void *sema = dispatch_semaphore_create(0);
    CHECK(props && sema);
    for (int frame = 1; frame <= 4; ++frame) {
        void *s = IOSurfaceCreate(props);
        CHECK(s && !IOSurfaceLock(s, 0, NULL));
        unsigned char *pixels = IOSurfaceGetBaseAddress(s);
        size_t stride = IOSurfaceGetBytesPerRow(s);
        for (unsigned y = 0; y < HEIGHT; ++y) {
            unsigned char *line = pixels + y * stride;
            for (unsigned x = 0; x < WIDTH; ++x) {
                line[4*x] = x;
                line[4*x+1] = y;
                line[4*x+2] = frame * 41;
                line[4*x+3] = 255;
            }
        }
        CHECK(!IOSurfaceUnlock(s, 0, NULL));
        if (frame == 1) {
            CHECK(SFBSwapchainSwapBegin(sc, 0, NULL));
            CHECK(SFBSwapchainSwapAddSurface(sc, s, 0, 0, NULL, r, r));
            CHECK(SFBSwapchainSwapCancel(sc, NULL));
        }
        CHECK(SFBSwapchainSwapBegin(sc, 0, NULL));
        CHECK(SFBSwapchainSwapAddSurface(sc, s, 0, 0, NULL, r, r));
        CFRelease(s);
        SFBSwapchainSwapSetCallback(sc, sema, NULL, ^(Ref error, Ref sent, uint64_t t, uint64_t next, void *ctx) {
            if (!error && sent == sc && t < next && ctx == sema) dispatch_semaphore_signal(ctx);
        });
        CHECK(SFBSwapchainSwapSubmit(sc, NULL));
        CHECK(!dispatch_semaphore_wait(sema, dispatch_time(0, 5000000000LL)));
        // The completion callback and the frame copy have independent queues.
        // Let the Linux reader verify this frame before producing the next.
        unsigned char token = frame;
        if (unattended) CHECK(copied(frame));
        else CHECK(write(1, &token, 1) == 1 && read(0, &token, 1) == 1 && token == frame);
    }
    dispatch_release(sema);
    CFRelease(sc);
    CFRelease(props);
    return 0;
}
