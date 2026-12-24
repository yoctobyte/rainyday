/* Rainyday mips: the 64-bit divisions the compiler calls for (libgcc's names),
   from the CPU's 32-bit one. Nothing here may divide 64 bits itself. */
#include <stdint.h>
#define DIV64 static inline
#include "../arm/div64.h"

uint64_t __udivdi3(uint64_t n, uint64_t d);
uint64_t __umoddi3(uint64_t n, uint64_t d);
int64_t __divdi3(int64_t n, int64_t d);
int64_t __moddi3(int64_t n, int64_t d);

static uint64_t udivmod(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint32_t nh = (uint32_t)(n >> 32), nl = (uint32_t)n, dh = (uint32_t)(d >> 32), dl = (uint32_t)d;
    if (!d)
        __builtin_trap();
    if (d > n) {
        *rem = n;
        return 0;
    }
    if (!nh) {                          /* (then d has no upper half either) */
        *rem = nl % dl;
        return nl / dl;
    }
    uint64_t q = 0;
    if (!dh) {                          /* a word at a time */
        uint32_t r;
        q = (uint64_t)(nh / dl) << 32;
        q |= div64(nh % dl, nl, dl, &r);
        *rem = r;
        return q;
    }
    int s = __builtin_clz(dh) - __builtin_clz(nh);
    d <<= s;
    for (; s >= 0; s--, d >>= 1)
        if (n >= d) {
            n -= d;
            q |= 1ULL << s;
        }
    *rem = n;
    return q;
}

static uint64_t mag(int64_t v) { return v < 0 ? -(uint64_t)v : (uint64_t)v; }

uint64_t __udivdi3(uint64_t n, uint64_t d) { uint64_t r; return udivmod(n, d, &r); }
uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; udivmod(n, d, &r); return r; }

int64_t __divdi3(int64_t n, int64_t d)  /* (toward zero; the remainder has n's sign) */
{
    uint64_t r, q = udivmod(mag(n), mag(d), &r);
    return (n < 0) != (d < 0) ? (int64_t)-q : (int64_t)q;
}

int64_t __moddi3(int64_t n, int64_t d)
{
    uint64_t r;
    udivmod(mag(n), mag(d), &r);
    return n < 0 ? (int64_t)-r : (int64_t)r;
}
