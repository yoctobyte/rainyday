/* Rainyday: a small LZ77 for blocks of at most 64 KiB (lib/lz.c): LZ4's
   block format (token, literals, 16-bit offset, match), byte for byte, so
   lz4's own tools can check it. Used by hibernation for its image. */
#ifndef RAINYDAY_LZ_H
#define RAINYDAY_LZ_H
#include <stdint.h>

#define LZ_HASH_BITS 12
struct lz_state { uint16_t table[1 << LZ_HASH_BITS]; };

/* src[0..n) into dst[0..cap): the length, or 0 when it does not fit */
uint32_t lz_compress(struct lz_state *st, const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap);

/* src[0..n) back into dst, which must come out exactly want bytes long:
   0, or -1 for anything malformed (never a byte outside dst or src) */
int lz_decompress(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t want);

#endif
