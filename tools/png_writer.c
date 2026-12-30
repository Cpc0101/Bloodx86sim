// Stream one captured BGRA frame into PNG without launching a video encoder.
// Keep simfb usable on small root filesystems without zlib or FFmpeg.
#include "png_writer.h"
#if __has_include(<zlib.h>)
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static struct {
    int (*init)(z_streamp, int, const char *, int);
    int (*encode)(z_streamp, int);
    int (*end)(z_streamp);
    uLong (*crc)(uLong, const Bytef *, uInt);
} z;

int bx_png_available(void) {
    void *lib = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
    z.init = dlsym(lib, "deflateInit_");
    z.encode = dlsym(lib, "deflate");
    z.end = dlsym(lib, "deflateEnd");
    z.crc = dlsym(lib, "crc32");
    if (z.init && z.encode && z.end && z.crc) return 1;
    dlclose(lib);
    return 0;
}

static void put32(uint8_t *dst, uint32_t v) {
    dst[0] = v >> 24;
    dst[1] = v >> 16;
    dst[2] = v >> 8;
    dst[3] = v;
}

static int chunk(FILE *out, const char *name, const uint8_t *bytes, unsigned count) {
    uint8_t header[8], check[4];
    put32(header, count);
    memcpy(header + 4, name, 4);
    uLong crc = z.crc(0, header + 4, 4);
    put32(check, count ? z.crc(crc, bytes, count) : crc);
    return fwrite(header, 1, sizeof header, out) == sizeof header &&
           (!count || fwrite(bytes, 1, count, out) == count) &&
           fwrite(check, 1, sizeof check, out) == sizeof check;
}

// Sub on the first row, Up on subsequent rows. Both filters are lossless
// modulo 256. The previous unfiltered row is already in the capture buffer.
static void scanline(uint8_t *dst, const uint8_t *src, unsigned bytes, unsigned y) {
    dst[0] = y ? 2 : 1;
    for (unsigned x = 0; x < bytes; x += 4) {
        static const uint8_t zero[4] = {0};
        const uint8_t *p = src + x;
        const uint8_t *prev = y ? p - bytes : x ? p - 4 : zero;
        dst[x+1] = p[2] - prev[2];
        dst[x+2] = p[1] - prev[1];
        dst[x+3] = p[0] - prev[0];
        dst[x+4] = p[3] - prev[3];
    }
}

int bx_png_write(FILE *out, const uint8_t *bgra, uint32_t w, uint32_t h) {
    static const uint8_t signature[] = {137,80,78,71,13,10,26,10};
    uint8_t ihdr[13] = {[8]=8, [9]=6}, compressed[32768];
    if (!w || !h || w > 16384 || h > 16384 || !bgra) return 0;
    uint8_t *row = malloc(4*w + 1);
    if (!row) return 0;
    z_stream stream = {0};
    if (z.init(&stream, 3, ZLIB_VERSION, sizeof stream) != Z_OK) { free(row); return 0; }
    int ok = 0;
    put32(ihdr, w);
    put32(ihdr+4, h);
    if (fwrite(signature, 1, 8, out) != 8 || !chunk(out, "IHDR", ihdr, sizeof ihdr)) goto done;
    stream.next_out = compressed;
    stream.avail_out = sizeof compressed;
    for (uint32_t y = 0; y < h; ++y) {
        scanline(row, bgra + y*4*w, 4*w, y);
        stream.next_in = row;
        stream.avail_in = 4*w + 1;
        int last = y + 1 == h;
        do {
            int status = z.encode(&stream, last ? Z_FINISH : Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END) goto done;
            if (!stream.avail_out || status == Z_STREAM_END) {
                if (!chunk(out, "IDAT", compressed, sizeof compressed - stream.avail_out)) goto done;
                stream.next_out = compressed;
                stream.avail_out = sizeof compressed;
            }
            if (status == Z_STREAM_END) break;
        } while (stream.avail_in || last);
    }
    ok = chunk(out, "IEND", NULL, 0) && !fflush(out);
done:
    z.end(&stream);
    free(row);
    return ok;
}
#else
int bx_png_available(void) { return 0; }
int bx_png_write(FILE *out, const uint8_t *bgra, uint32_t w, uint32_t h) {
    (void)out; (void)bgra; (void)w; (void)h;
    return 0;
}
#endif
