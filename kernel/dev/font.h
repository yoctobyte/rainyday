/* Gibux: the screen console's font (dev/font.c). */
#ifndef GIBUX_FONT_H
#define GIBUX_FONT_H
#include <stdint.h>

#define FONT_W 5
#define FONT_H 8

void font_init(void);
const uint8_t *font_glyph(unsigned ch);  /* FONT_H rows, bit FONT_W-1 leftmost */

#endif
