/* Rainyday arm: 64 bits divided by 32 with the CPU's 32-bit division, for
   div.c and the vDSO (vdso.c), each with a copy: DIV64 says how it is
   declared. */
#include <stdint.h>

/* (hi:lo) / v, for hi < v: two digits of 16 bits (Knuth's algorithm D) */
DIV64 uint32_t div64(uint32_t hi, uint32_t lo, uint32_t v, uint32_t *rem)
{
    int s = __builtin_clz(v);
    v <<= s;
    uint32_t v1 = v >> 16, v0 = v & 0xFFFF;
    uint32_t n = s ? hi << s | lo >> (32 - s) : hi, l = lo << s, q[2];
    for (int i = 0; i < 2; i++) {
        uint32_t d = i ? l & 0xFFFF : l >> 16;
        uint32_t t = n / v1, r = n - t * v1;
        while (t > 0xFFFF || t * v0 > (r << 16 | d)) {
            t--;
            r += v1;
            if (r > 0xFFFF)
                break;
        }
        q[i] = t;
        n = (n << 16 | d) - t * v;
    }
    *rem = n >> s;
    return q[0] << 16 | q[1];
}
