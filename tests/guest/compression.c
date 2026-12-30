#include "guest.h"
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)
extern int *__error(void);
extern int fchflags(int, unsigned), chflags(const char *, unsigned);
extern int fsetxattr(int, const char *, const void *, size_t, unsigned, unsigned);
extern int setxattr(const char *, const char *, const void *, size_t, unsigned, unsigned);
extern long fgetxattr(int, const char *, void *, size_t, unsigned, unsigned);
extern long getxattr(const char *, const char *, void *, size_t, unsigned, unsigned);
extern long flistxattr(int, char *, size_t, unsigned);
extern int removexattr(const char *, const char *, unsigned);
extern long pread(int, void *, size_t, long);
extern int unlink(const char *);
extern size_t compression_encode_buffer(void *, size_t, const void *, size_t, void *, unsigned);
extern size_t compression_decode_buffer(void *, size_t, const void *, size_t, void *, unsigned);
extern size_t compression_encode_scratch_buffer_size(unsigned);
extern size_t compression_decode_scratch_buffer_size(unsigned);
struct header { uint32_t magic, type; uint64_t size; };

int main(void) {
    unsigned char data[2048], output[4096], decoded[2048];
    for (int i = 0; i < 2048; ++i) data[i] = (i % 19) + '0';
    unsigned codecs[] = {0x900, 0x801};
    for (int i = 0; i < 2; ++i) {
        unsigned kind = codecs[i];
        size_t space = compression_encode_scratch_buffer_size(kind);
        CHECK((space > 0) == (kind == 0x801));
        CHECK((compression_decode_scratch_buffer_size(kind) > 0) == (kind == 0x801));
        size_t bytes = compression_encode_buffer(output, sizeof output, data, sizeof data, NULL, kind);
        CHECK(bytes && bytes < 128);
        if (i) CHECK(!memcmp(output, "bvxn", 4));
        CHECK(compression_decode_buffer(decoded, sizeof decoded, output, bytes, NULL, kind) == sizeof decoded);
        CHECK(!memcmp(data, decoded, sizeof data));
        CHECK(!compression_decode_buffer(decoded, sizeof decoded, output, bytes - 1, NULL, kind));
        CHECK(!compression_encode_buffer(output, 5, data, sizeof data, NULL, kind));
    }
    CHECK(!compression_encode_buffer(output, sizeof output, data, sizeof data, NULL, 0x777));
    const char *path = "/tmp/storage", *name = "org.example.id", *resource = "com.apple.ResourceFork";
    const char *attr = "com.apple.decmpfs";
    int fd = open(path, 0x602, 0600);
    CHECK(fd >= 3 && !setxattr(path, name, "abc", 3, 0, 2));
    CHECK(fsetxattr(fd, name, "def", 3, 0, 2) == -1 && *__error() == 17);
    CHECK(fgetxattr(fd, name, NULL, 0, 0, 0) == 3);
    CHECK(getxattr(path, name, output, 2, 0, 0) == -1 && *__error() == 34);
    CHECK(!fsetxattr(fd, name, "xyz", 3, 0, 4));
    CHECK(getxattr(path, name, output, sizeof output, 0, 0) == 3 && !memcmp(output, "xyz", 3));
    CHECK(flistxattr(fd, NULL, 0, 0) == 15 && flistxattr(fd, (char *)output, 15, 0) == 15);
    CHECK(!strcmp(name, (char *)output) && !removexattr(path, name, 0));
    CHECK(fgetxattr(fd, name, NULL, 0, 0, 0) == -1 && *__error() == 93);
    CHECK(!fsetxattr(fd, resource, "abc", 3, 8, 0));
    CHECK(fgetxattr(fd, resource, output, 2, 7, 0) == 2 && !output[0] && output[1] == 'a');
    struct header h = {0x636d7066, 8, 2048};
    CHECK(!fsetxattr(fd, attr, &h, sizeof h, 0, 0));
    CHECK(fchflags(fd, 32) == -1 && *__error() == 22);
    CHECK(pread(fd, decoded, sizeof decoded, 0) == 0);
    h.size = UINT64_MAX;
    CHECK(!fsetxattr(fd, attr, &h, sizeof h, 0, 0));
    CHECK(fchflags(fd, 32) == -1 && *__error() == 27);
    h.size = sizeof data;
    CHECK(!fsetxattr(fd, attr, &h, sizeof h, 0, 0));
    uint32_t offsets[2] = {8, 8};
    offsets[1] += compression_encode_buffer(output + 8, sizeof output - 8, data, sizeof data, NULL, 0x900);
    memcpy(output, offsets, 8);
    CHECK(!fsetxattr(fd, resource, output, offsets[1], 0, 0) && !chflags(path, 32));
    CHECK(pread(fd, decoded, sizeof decoded, 0) == sizeof decoded && !memcmp(data, decoded, sizeof data));
    CHECK(flistxattr(fd, NULL, 0, 0) == 0 && !unlink(path));
    CHECK(!fsetxattr(fd, name, "a", 1, 0, 0));
    CHECK(!close(fd));
    return 0;
}
