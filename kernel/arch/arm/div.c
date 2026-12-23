/* Rainyday arm: 64-bit division from the CPU's 32-bit one (aeabi.S has the
   names the compiler calls). Nothing here may divide 64 bits itself. */
#include <stdint.h>

uint64_t arm_udivmod64(uint64_t n, uint64_t d, uint64_t *rem);
int64_t arm_sdivmod64(int64_t n, int64_t d, int64_t *rem);

uint64_t arm_udivmod64(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint32_t nh = (uint32_t)(n >> 32), nl = (uint32_t)n, dh = (uint32_t)(d >> 32), dl = (uint32_t)d;
    if (d > n || !d) {
        *rem = n;
        return 0;
    }
    if (!nh) {                          /* (then d has no upper half either) */
        *rem = nl % dl;
        return nl / dl;
    }
    uint64_t q = 0;
    if (!dh && dl <= 0xFFFF) {          /* long division, 16 bits a step */
        uint32_t r = nh % dl, a = r << 16 | nl >> 16, qm = a / dl;
        r = a % dl;
        a = r << 16 | (nl & 0xFFFF);
        *rem = a % dl;
        return (uint64_t)(nh / dl) << 32 | ((uint64_t)qm << 16) + a / dl;
    }
    if (!dh) {                          /* the upper word at once, the rest bit by bit */
        q = (uint64_t)(nh / dl) << 32;
        n = (uint64_t)(nh % dl) << 32 | nl;
        if (n < d) {
            *rem = n;
            return q;
        }
    }
    int s = __builtin_clzll(d) - __builtin_clzll(n);
    d <<= s;
    for (; s >= 0; s--, d >>= 1)
        if (n >= d) {
            n -= d;
            q |= 1ULL << s;
        }
    *rem = n;
    return q;
}

int64_t arm_sdivmod64(int64_t n, int64_t d, int64_t *rem)       /* (toward zero; the remainder has n's sign) */
{
    uint64_t r, q = arm_udivmod64(n < 0 ? -(uint64_t)n : (uint64_t)n, d < 0 ? -(uint64_t)d : (uint64_t)d, &r);
    *rem = n < 0 ? (int64_t)-r : (int64_t)r;
    return (n < 0) != (d < 0) ? (int64_t)-q : (int64_t)q;
}
