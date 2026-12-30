#ifndef BX_PNG_WRITER_H
#define BX_PNG_WRITER_H
#include <stdint.h>
#include <stdio.h>

int bx_png_available(void);
int bx_png_write(FILE *, const uint8_t *bgra, uint32_t width, uint32_t height);
#endif
