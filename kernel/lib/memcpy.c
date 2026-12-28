/* Rainyday: memset and memcpy, portable: a word at a time where they can.
   An arch may bring its own instead (MEM_SRCS in its arch.mk: x86-64's
   arch/x86_64/memcpy.S, the CPU's string instructions). */
#define RAINYDAY_STRING_IMPL           /* (the functions themselves, not the builtins) */
#include "string.h"
#include <stdint.h>

/* memset, memcpy and memmove go a word at a time where they can: frames
   are zeroed and copied with them (a page fault, a fork's copy on write),
   so they are among the kernel's busiest code. The word type may alias
   anything, as in musl. */
typedef uint64_t __attribute__((__may_alias__)) word;
typedef unsigned long __attribute__((__may_alias__)) uword;
#define W sizeof(uword)
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define FIRST(w, bits) ((w) << (bits))
#define LAST(w, bits)  ((w) >> (bits))
#else
#define FIRST(w, bits) ((w) >> (bits))
#define LAST(w, bits)  ((w) << (bits))
#endif

void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    for (; n && ((uintptr_t)d & 7); n--)
        *d++ = (unsigned char)c;
    word w = (unsigned char)c * 0x0101010101010101ULL;
    word *q = (word *)d;
    for (; n >= 32; n -= 32, q += 4) {
        q[0] = w;
        q[1] = w;
        q[2] = w;
        q[3] = w;
    }
    for (; n >= 8; n -= 8)
        *q++ = w;
    d = (unsigned char *)q;
    while (n--)
        *d++ = (unsigned char)c;
    return dst;
}

/* forward, a word at a time when both ends can be aligned alike */
static void copy_forward(unsigned char *d, const unsigned char *s, size_t n)
{
    if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
        for (; n && ((uintptr_t)d & 7); n--)
            *d++ = *s++;
        word *q = (word *)d;
        const word *r = (const word *)s;
        for (; n >= 32; n -= 32, q += 4, r += 4) {
            q[0] = r[0];
            q[1] = r[1];
            q[2] = r[2];
            q[3] = r[3];
        }
        for (; n >= 8; n -= 8)
            *q++ = *r++;
        d = (unsigned char *)q;
        s = (const unsigned char *)r;
    } else if (n >= 32) {               /* (a packet's seldom can) dst aligned, each word put together of src's two */
        for (; (uintptr_t)d & (W - 1); n--)
            *d++ = *s++;
        unsigned at = (uintptr_t)s & (W - 1);
        if (!at) {
            for (; n >= W; n -= W, d += W, s += W)
                *(uword *)d = *(const uword *)s;
        } else {
            const uword *r = (const uword *)(s - at);
            unsigned long w = *r++;
            for (; n >= W; n -= W, d += W, s += W) {
                unsigned long x = *r++;         /* (it holds s's byte W - 1: none past what is asked) */
                *(uword *)d = FIRST(w, at * 8) | LAST(x, (W - at) * 8);
                w = x;
            }
        }
    }
    while (n--)
        *d++ = *s++;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    copy_forward(dst, src, n);
    return dst;
}
