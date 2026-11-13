#include "string.h"
#include <stdint.h>

/* memset, memcpy and memmove go a word at a time where they can: frames
   are zeroed and copied with them (a page fault, a fork's copy on write),
   so they are among the kernel's busiest code. The word type may alias
   anything, as in musl. */
typedef uint64_t __attribute__((__may_alias__)) word;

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
    }
    while (n--)
        *d++ = *s++;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    copy_forward(dst, src, n);
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d <= s || d >= s + n) {
        copy_forward(d, s, n);
        return dst;
    }
    d += n;
    s += n;
    if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
        for (; n && ((uintptr_t)d & 7); n--)
            *--d = *--s;
        word *q = (word *)d;
        const word *r = (const word *)s;
        for (; n >= 8; n -= 8)
            *--q = *--r;
        d = (unsigned char *)q;
        s = (const unsigned char *)r;
    }
    while (n--)
        *--d = *--s;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++)
        if (*a != *b || !*a)
            return (unsigned char)*a - (unsigned char)*b;
    return 0;
}
