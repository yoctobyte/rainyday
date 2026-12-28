/* Rainyday: the string functions the kernel (and the compiler) need. */
#ifndef RAINYDAY_LIB_STRING_H
#define RAINYDAY_LIB_STRING_H

#include <stddef.h>

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);

/* The kernel is built -fno-builtin (no libc to stand for), so a memcpy
   of 4 bytes was a call: get32's, a checksum's every word. As Linux's
   string.h: the compiler's own, inline when the size is known and small,
   still these functions otherwise. (Not where they are defined.) Only
   where an arch's CFLAGS ask for it (RAINYDAY_INLINE_STRING: x86-64 and
   i686, which load any word unaligned): elsewhere a copy inlined through
   a struct's pointer would assume its alignment, and MIPS, ARMv6, xtensa,
   RISC-V (or any CPU before its MMU is on) fault on a packet's odd one. */
#if defined(RAINYDAY_INLINE_STRING) && !defined(RAINYDAY_STRING_IMPL) && defined(__has_builtin)
#if __has_builtin(__builtin_memcpy) && __has_builtin(__builtin_memset)
#define memcpy(d, s, n) __builtin_memcpy(d, s, n)
#define memset(d, c, n) __builtin_memset(d, c, n)
#endif
#endif

#endif
