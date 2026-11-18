/* Rainyday: the layout of what programs pass the kernel, where it depends on
   their word size. A program's long and pointers are 8 bytes, or 4 where
   the arch says USER_ILP32 (Xtensa); the kernel's own types stay 64-bit,
   and these read and write the program's. Linux's compat layer, for a
   kernel that has only the one ABI. */
#ifndef RAINYDAY_UABI_H
#define RAINYDAY_UABI_H

#include <stdint.h>
#include "asm/layout.h"
#include "lib/string.h"

#ifdef USER_ILP32
#define UWORD 4
#else
#define UWORD 8
#endif

/* a long or pointer of the program's at b */
static inline void put_word(void *b, uint64_t v)
{
    if (UWORD == 4) {
        uint32_t w = (uint32_t)v;
        memcpy(b, &w, 4);
    } else {
        memcpy(b, &v, 8);
    }
}

static inline uint64_t get_word(const void *b)
{
    if (UWORD == 4) {
        uint32_t w;
        memcpy(&w, b, 4);
        return w;
    }
    uint64_t v;
    memcpy(&v, b, 8);
    return v;
}

/* a system call's argument of a signed word type (long, off_t): a 32-bit
   program's comes zero-extended in the frame */
static inline int64_t arg_long(uint64_t a)
{
    return UWORD == 4 ? (int64_t)(int32_t)a : (int64_t)a;
}

/* struct iovec { void *base; size_t len; } */
#define IOVEC_SIZE (2 * UWORD)
static inline uint64_t iov_base(unsigned long iov, long i) { return get_word((const char *)iov + i * IOVEC_SIZE); }
static inline uint64_t iov_len(unsigned long iov, long i) { return get_word((const char *)iov + i * IOVEC_SIZE + UWORD); }

/* struct rusage: two timevals, then 14 longs */
#define RUSAGE_SIZE (18 * UWORD)

#endif
