/* Rainyday i686: the 64-bit divisions the compiler calls for (libgcc's names),
   from the CPU's 64 by 32 bit one. Nothing here may divide 64 bits itself. */
#include <stdint.h>

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem);
int64_t __divmoddi4(int64_t n, int64_t d, int64_t *rem);
uint64_t __udivdi3(uint64_t n, uint64_t d);
uint64_t __umoddi3(uint64_t n, uint64_t d);
int64_t __divdi3(int64_t n, int64_t d);
int64_t __moddi3(int64_t n, int64_t d);

/* hi:lo / d, hi < d */
static inline uint32_t divl(uint32_t hi, uint32_t lo, uint32_t d, uint32_t *r)
{
    uint32_t q;
    __asm__ ("divl %4" : "=a"(q), "=d"(*r) : "0"(lo), "1"(hi), "rm"(d) : "cc");
    return q;
}

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint32_t nh = (uint32_t)(n >> 32), dh = (uint32_t)(d >> 32), r;
    if (!dh) {                          /* a word at a time (by zero: the CPU's fault) */
        uint32_t qh = 0;
        r = nh;
        if (nh >= (uint32_t)d)
            qh = divl(0, nh, (uint32_t)d, &r);
        uint32_t ql = divl(r, (uint32_t)n, (uint32_t)d, &r);
        *rem = r;
        return (uint64_t)qh << 32 | ql;
    }
    /* the quotient fits in 32 bits: an estimate from the upper 32 bits of
       the divisor, at most 2 too large (Hacker's Delight, divlu) */
    int s = __builtin_clz(dh);
    uint32_t top = (uint32_t)(d << s >> 32), ign;
    uint64_t n1 = n >> 1;
    uint32_t q = divl((uint32_t)(n1 >> 32), (uint32_t)n1, top, &ign);
    q = q >> (31 - s);
    if (q)
        q--;
    uint64_t left = n - q * d;
    while (left >= d) {
        q++;
        left -= d;
    }
    *rem = left;
    return q;
}

int64_t __divmoddi4(int64_t n, int64_t d, int64_t *rem)         /* (toward zero; the remainder has n's sign) */
{
    uint64_t r, q = __udivmoddi4(n < 0 ? -(uint64_t)n : (uint64_t)n, d < 0 ? -(uint64_t)d : (uint64_t)d, &r);
    *rem = n < 0 ? (int64_t)-r : (int64_t)r;
    return (n < 0) != (d < 0) ? (int64_t)-q : (int64_t)q;
}

uint64_t __udivdi3(uint64_t n, uint64_t d) { uint64_t r; return __udivmoddi4(n, d, &r); }
uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; __udivmoddi4(n, d, &r); return r; }
int64_t __divdi3(int64_t n, int64_t d) { int64_t r; return __divmoddi4(n, d, &r); }
int64_t __moddi3(int64_t n, int64_t d) { int64_t r; __divmoddi4(n, d, &r); return r; }
