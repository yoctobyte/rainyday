/* Rainyday: byte order. What devices, disks and firmware tables hold is
   little-endian, what networks carry big-endian, whichever the CPU is:
   to_le32(x) is x as such a field holds it, and a field's value from what it
   holds (the same either way). On a little-endian CPU the le ones do
   nothing. */
#ifndef RAINYDAY_ENDIAN_H
#define RAINYDAY_ENDIAN_H

#include <stdint.h>

#if defined __BYTE_ORDER__ && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define CPU_BIG_ENDIAN 1
#else
#define CPU_BIG_ENDIAN 0
#endif

static inline uint16_t swap16(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }
static inline uint32_t swap32(uint32_t v)
{
    return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
}
static inline uint64_t swap64(uint64_t v) { return (uint64_t)swap32((uint32_t)v) << 32 | swap32((uint32_t)(v >> 32)); }

static inline uint16_t to_le16(uint16_t v) { return CPU_BIG_ENDIAN ? swap16(v) : v; }
static inline uint32_t to_le32(uint32_t v) { return CPU_BIG_ENDIAN ? swap32(v) : v; }
static inline uint64_t to_le64(uint64_t v) { return CPU_BIG_ENDIAN ? swap64(v) : v; }
static inline uint16_t to_be16(uint16_t v) { return CPU_BIG_ENDIAN ? v : swap16(v); }
static inline uint32_t to_be32(uint32_t v) { return CPU_BIG_ENDIAN ? v : swap32(v); }
static inline uint64_t to_be64(uint64_t v) { return CPU_BIG_ENDIAN ? v : swap64(v); }

#endif
