#include "cf.h"
extern long write(int, const void *, size_t);
extern int unlink(const char *);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

static Ref load(const char *xml, long *format) {
    const char *path = "/tmp/capabilities.plist";
    int fd = open(path, 0x602, 0600);
    long size = (long)strlen(xml);
    if (fd < 0 || write(fd, xml, size) != size || close(fd)) abort();
    Ref url = CFURLCreateFromFileSystemRepresentation(NULL, (const unsigned char *)path, strlen(path), false);
    Ref stream = CFReadStreamCreateWithFile(NULL, url);
    CFRelease(url);
    if (!stream || !CFReadStreamOpen(stream)) abort();
    Ref result = CFPropertyListCreateWithStream(NULL, stream, 0, 0, format, NULL);
    CFReadStreamClose(stream);
    CFRelease(stream);
    if (unlink(path)) abort();
    return result;
}
int main(void) {
    long type = 0;
    Ref plist = load("<?xml version='1.0'?>\n<!DOCTYPE plist>\n<plist version='1.0'>"
        "<dict><key>displays</key><array><!-- built-in --><dict>"
        "<key>name</key><string>One &amp; two</string><key>width</key><integer>190</integer>"
        "</dict></array></dict></plist>", &type);
    CHECK(plist && type == 100);
    Ref displays = CFDictionaryGetValue(plist, BX_STRING("displays"));
    CHECK(CFArrayGetCount(displays) == 1);
    Ref first = CFArrayGetValueAtIndex(displays, 0);
    CHECK(CFEqual(CFDictionaryGetValue(first, BX_STRING("name")), BX_STRING("One & two")));
    long width;
    CHECK(CFNumberGetValue(CFDictionaryGetValue(first, BX_STRING("width")), 10, &width) && width == 190);
    CFRelease(plist);
    CHECK(!load("<plist><dict><key>bad</key></dict></plist>", NULL));
    CHECK(!load("<plist><string>&unknown;</string></plist>", NULL));
    CHECK(!load("<plist><array><integer>0</integer></array>", NULL));
    return 0;
}
