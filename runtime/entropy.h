#ifndef BX_ENTROPY_H
#define BX_ENTROPY_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Process one bvx1/bvx2 block. The output window includes prior blocks
// for backwards references. Return compressed bytes consumed or zero.
size_t bx_fse_unpack(uint8_t *dst, size_t previous, size_t size, const uint8_t *src, size_t n);
size_t bx_fse_pack(uint8_t *dst, size_t cap, const uint8_t *src, size_t n);
size_t bx_fse_workspace(bool encode);
#endif
