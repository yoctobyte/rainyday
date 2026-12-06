/* Rainyday: crc32c (Castagnoli), without the final inversion (ext4 and
   others chain it). The CPU's instruction where there is one, else
   slicing by 8 (lib/crc32c.c). */
#ifndef RAINYDAY_LIB_CRC32C_H
#define RAINYDAY_LIB_CRC32C_H
#include <stdint.h>
#include <stddef.h>

uint32_t crc32c(uint32_t crc, const void *data, size_t n);

#endif
