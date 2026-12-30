#include "surface.h"
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
extern Ref CFStringCreateWithFormat(Ref, Ref, Ref, ...);
extern long CFGetRetainCount(Ref);

int main(void) {
    Ref name = CFStringCreateWithCString(0, "IOSurfaceWidth", UTF8);
    CHECK(name && CFEqual(name, kIOSurfaceWidth));
    Ref text = CFStringCreateWithFormat(0, 0, BX_STRING("display-%d"), 42);
    char buf[48];
    CHECK(CFStringGetCString(text, buf, sizeof buf, UTF8) && !strcmp(buf, "display-42"));
    CFRelease(text);
    void *values = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    CHECK(values && !IOSurfaceCreate(values));
    Ref w = CFNumberCreate(NULL, 9, &(int){127});
    CFDictionarySetValue(values, name, w);
    CFRelease(name);
    CHECK(CFDictionaryGetValue(values, kIOSurfaceWidth) == w);
    CFRelease(w);
    Ref h = CFNumberCreate(NULL, 10, &(long){64});
    CFDictionarySetValue(values, kIOSurfaceHeight, h);
    CFRelease(h);
    void *s = IOSurfaceCreate(values);
    CHECK(s && IOSurfaceGetID(s));
    CHECK(IOSurfaceGetWidth(s) == 127 && IOSurfaceGetHeight(s) == 64);
    CHECK(IOSurfaceGetBytesPerRow(s) == 512 && IOSurfaceGetAllocSize(s) == 32768);
    CHECK(IOSurfaceGetBytesPerElement(s) == 4 && !IOSurfaceGetSeed(s));
    uint32_t seed = 100;
    CHECK(!IOSurfaceLock(s, 0, &seed) && !seed);
    CHECK(IOSurfaceLock(s, 3, NULL));
    unsigned *pixels = IOSurfaceGetBaseAddress(s);
    pixels[0] = 0x10203040;
    CHECK(!IOSurfaceUnlock(s, 0, &seed) && seed == 1);
    CHECK(!IOSurfaceLock(s, 1, NULL) && !IOSurfaceLock(s, 1, NULL));
    CHECK(IOSurfaceLock(s, 2, NULL) && *(unsigned *)IOSurfaceGetBaseAddress(s) == 0x10203040);
    CHECK(!IOSurfaceUnlock(s, 1, NULL) && !IOSurfaceUnlock(s, 1, NULL));
    CHECK(IOSurfaceUnlock(s, 1, NULL) && IOSurfaceGetSeed(s) == 1);
    CFDictionarySetValue(values, kIOSurfaceBytesPerRow, CFDictionaryGetValue(values, kIOSurfaceHeight));
    CHECK(!IOSurfaceCreate(values));
    CFRelease(values);
    void *a = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
    CFArrayAppendValue(a, s);
    CHECK(CFGetRetainCount(s) == 2 && CFArrayGetValueAtIndex(a, 0) == s);
    CFRelease(s);
    CFRelease(a);
    return 0;
}
