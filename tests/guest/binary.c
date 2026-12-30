#include "cf.h"
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
extern long write(int, const void *, size_t);
int main(void) {
    Ref text = CFStringCreateWithFormat(NULL, NULL, BX_STRING("key-%d-%@"), 17, BX_STRING("üñî😀汉"));
    char buf[72];
    CHECK(CFStringGetCString(text, buf, sizeof buf, UTF8) && !strcmp(buf, "key-17-üñî😀汉"));
    CHECK(CFStringGetLength(text) == 13 && CFEqual(text, BX_STRING("key-17-üñî😀汉")));
    CHECK(!CFStringCreateWithCharacters(NULL, (uint16_t[]){0xd812}, 1));
    CHECK(!CFStringCreateWithBytes(NULL, (uint8_t[]){0xc0, 0x80}, 2, UTF8, false));
    CFRelease(text);
    void *data = CFDataCreateMutable(NULL, 0);
    uint8_t block[8192];
    for (;;) {
        long n = read(0, block, sizeof block);
        CHECK(n >= 0);
        if (!n) break;
        CFDataAppendBytes(data, block, n);
    }
    Index kind = 0;
    Ref value = CFPropertyListCreateWithData(NULL, data, 0, &kind, NULL);
    CFRelease(data);
    if (!value) return 3;
    CHECK(kind == 100 || kind == 200);
    Ref output = CFPropertyListCreateData(NULL, value, 200, 0, NULL);
    CHECK(output);
    Ref again = CFPropertyListCreateWithData(NULL, output, 0, &kind, NULL);
    CHECK(again && kind == 200 && CFEqual(value, again));
    CFRelease(again);
    CFRelease(value);
    const uint8_t *p = CFDataGetBytePtr(output);
    for (long n = CFDataGetLength(output); n;) {
        long count = write(1, p, n);
        CHECK(count > 0);
        n -= count;
        p += count;
    }
    CFRelease(output);
    return 0;
}
