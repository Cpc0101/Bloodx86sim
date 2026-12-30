#ifndef BX_CODEC_H
#define BX_CODEC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { BX_LZ4 = 0x100, BX_LZ4_RAW = 0x101, BX_DEFLATE = 0x205,
       BX_LZMA = 0x306, BX_LZFSE = 0x801, BX_LZVN = 0x900, BX_BROTLI = 0xb02 };
size_t bx_codec(unsigned, bool, uint8_t *, size_t, const uint8_t *, size_t);
bool bx_zstream(uint8_t *, size_t, const uint8_t *, size_t);
enum { BX_BLOCK_LIMIT = 32 << 20, BX_HISTORY = 262139 };
size_t bx_block_need(unsigned, const uint8_t *, size_t, size_t *);
bool bx_raw_lz4(uint8_t *, size_t, size_t, const uint8_t *, size_t, size_t *, bool);
bool bx_block_decode(unsigned, uint8_t *, size_t, size_t, const uint8_t *, size_t, size_t *);
size_t bx_unpack(unsigned, uint8_t *, size_t, const uint8_t *, size_t, bool);
#endif
