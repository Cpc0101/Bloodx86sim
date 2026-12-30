#ifndef BX_CODEC_STREAM_H
#define BX_CODEC_STREAM_H
#include "codec.h"

struct bx_io {
    const uint8_t *src;
    uint8_t *dst;
    size_t input, room;
};
struct bx_native_codec;
struct bx_native_codec *bx_native_codec_open(unsigned, bool);
int bx_native_codec_process(struct bx_native_codec *, struct bx_io *, bool);
void bx_native_codec_close(struct bx_native_codec *);
size_t bx_deflate_guest(bool, uint8_t *, size_t, const uint8_t *, size_t);
#endif
