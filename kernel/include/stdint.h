/* Rainyday: the kernel's own fixed-width types, the same on every arch (as
   Linux's u8..u64): 64 bits is always long long, so "%llu" prints a
   uint64_t on x86-64 and on a 32-bit chip alike, and 32 bits is always
   int (the ESP toolchains' newlib makes it long). Pointer-sized integers
   are long, as both LP64 and ILP32 have it. */
#ifndef RAINYDAY_STDINT_H
#define RAINYDAY_STDINT_H

typedef signed char        int8_t;
typedef unsigned char      uint8_t;
typedef short              int16_t;
typedef unsigned short     uint16_t;
typedef int                int32_t;
typedef unsigned int       uint32_t;
typedef long long          int64_t;
typedef unsigned long long uint64_t;
typedef long               intptr_t;
typedef unsigned long      uintptr_t;

#define INT8_MAX    127
#define UINT8_MAX   255
#define INT16_MAX   32767
#define UINT16_MAX  65535
#define INT32_MAX   2147483647
#define UINT32_MAX  4294967295U
#define INT64_MAX   9223372036854775807LL
#define UINT64_MAX  18446744073709551615ULL

#endif
