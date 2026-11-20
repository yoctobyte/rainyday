#include "string.h"
#include <stdint.h>

/* (memset and memcpy: lib/memcpy.c, or the arch's own) */
typedef uint64_t __attribute__((__may_alias__)) word;

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d + n <= s || d >= s + n) {
        memcpy(d, s, n);                /* (apart: whichever memcpy the arch has) */
        return dst;
    }
    if (d < s) {                        /* overlapping, forward: a word at a time where both align */
        if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
            for (; n && ((uintptr_t)d & 7); n--)
                *d++ = *s++;
            word *q = (word *)d;
            const word *r = (const word *)s;
            for (; n >= 8; n -= 8)
                *q++ = *r++;
            d = (unsigned char *)q;
            s = (const unsigned char *)r;
        }
        while (n--)
            *d++ = *s++;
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
