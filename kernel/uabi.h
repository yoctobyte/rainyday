/* Rainyday: the layout of what programs pass the kernel, where it depends on
   their word size. A program's long and pointers are 8 bytes, or 4 where
   the arch says USER_ILP32 (Xtensa); the kernel's own types stay 64-bit,
   and these read and write the program's. Linux's compat layer, for a
   kernel that has only the one ABI. */
#ifndef RAINYDAY_UABI_H
#define RAINYDAY_UABI_H

#include <stdint.h>
#include "asm/layout.h"
#include "endian.h"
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

/* A set of bits in the program's longs (signals, CPUs, select's descriptors),
   64 of them, read or written as one number: a big-endian CPU has two
   32-bit longs the other way round. Either way the same. */
static inline uint64_t ubits(uint64_t v)
{
    return CPU_BIG_ENDIAN && UWORD == 4 ? v << 32 | v >> 32 : v;
}

/* a system call's argument of a signed word type (long, off_t): a 32-bit
   program's comes zero-extended in the frame */
/* an inode number as programs see it: their ino_t is a long (a 32-bit libc
   takes a larger one for an error, EOVERFLOW) */
static inline uint64_t ino_out(uint64_t ino)
{
    return UWORD == 4 ? (uint32_t)(ino ^ ino >> 32) : ino;
}

static inline int64_t arg_long(uint64_t a)
{
    return UWORD == 4 ? (int64_t)(int32_t)a : (int64_t)a;
}

/* struct iovec { void *base; size_t len; } */
#define IOVEC_SIZE (2 * UWORD)
static inline uint64_t iov_base(unsigned long iov, long i) { return get_word((const char *)iov + i * IOVEC_SIZE); }
static inline uint64_t iov_len(unsigned long iov, long i) { return get_word((const char *)iov + i * IOVEC_SIZE + UWORD); }

/* struct msghdr: name, namelen, iov, iovlen, control, controllen, flags, a
   word each; struct mmsghdr: that and an unsigned */
#define MSGHDR_SIZE       (7 * UWORD)
#define MSGHDR_NAMELEN    UWORD         /* (where recvmsg's answers go) */
#define MSGHDR_CONTROLLEN (5 * UWORD)
#define MSGHDR_FLAGS      (6 * UWORD)
#define MMSGHDR_SIZE      (8 * UWORD)
/* struct cmsghdr: its length, a word; level, type; then the data, the next
   one at a word's boundary */
#define CMSG_HDR          (UWORD + 8)
#define CMSG_SPACE(n)     ((CMSG_HDR + (uint64_t)(n) + UWORD - 1) & ~(uint64_t)(UWORD - 1))
static inline void cmsg_head(uint8_t *c, uint64_t len, int32_t level, int32_t type)
{
    put_word(c, CMSG_HDR + len);
    memcpy(c + UWORD, &level, 4);
    memcpy(c + UWORD + 4, &type, 4);
}

/* n iovecs read from the program into 64-bit pairs (iov: n * 16 bytes) */
#define IOVECS_WIDEN(iov, n) do {                                                   \
        if (UWORD == 4)                 /* (in place, the last first) */            \
            for (uint64_t i_ = (n) * 2; i_-- > 0;)                                  \
                (iov)[i_] = get_word((const uint8_t *)(iov) + i_ * UWORD);          \
    } while (0)

/* siginfo_t: signo, errno, code (MIPS: code, errno), then a union at a word's
   boundary; the places, in ints */
#ifdef ARCH_SIGINFO_SWAPPED
#define SI_CODE_AT  1
#define SI_ERRNO_AT 2
#else
#define SI_CODE_AT  2
#define SI_ERRNO_AT 1
#endif
#define SI_FIELDS (UWORD == 4 ? 12 : 16)

/* struct input_event: its time two longs, then type, code, value */
#define INPUT_EVENT_SIZE (2 * UWORD + 8)

/* System V IPC's structures (ipc.c) */
#ifdef USER_ILP32
#ifdef ARCH_IPC_HIGH_LAST
#define SHMID_SIZE   72
#else
#define SHMID_SIZE   84
#endif
#define SHMINFO_SIZE 36
#define MSQID_SIZE   88
#else
#define SHMID_SIZE   112
#define SHMINFO_SIZE 72
#define MSQID_SIZE   120
#endif

/* struct rusage: two timevals, then 14 longs */
#define RUSAGE_SIZE (18 * UWORD)

#endif
