/* Rainyday: softfp.h's arithmetic. A number is taken apart to a sign, an
   exponent and 64 bits of which the top one is set: value = m / 2^63 * 2^e.
   A double's leave 11 spare below; what is lost under the lowest is kept as
   that bit set ("jam"), enough to round right. No 64-bit division, no call
   into a library. */
#include "softfp.h"

enum { ZERO, NUM, INF, NAN };
struct num { int kind, sign, e; uint64_t m; };

static int top(uint64_t m)              /* zeros above the highest bit set; m is not 0 */
{
    uint32_t h = (uint32_t)(m >> 32);
    return h ? __builtin_clz(h) : 32 + __builtin_clz((uint32_t)m);
}

static uint64_t jam(uint64_t m, int n)  /* m >> n, a lost bit remembered */
{
    if (n <= 0)
        return m;
    if (n > 63)
        return m != 0;
    return m >> n | ((m << (64 - n)) != 0);
}

static int frac(int dbl) { return dbl ? 52 : 23; }
static int bias(int dbl) { return dbl ? 1023 : 127; }
static uint64_t inf(int sign, int dbl) { return (uint64_t)sign << (dbl ? 63 : 31) | (uint64_t)(2 * bias(dbl) + 1) << frac(dbl); }

static uint64_t default_nan(const struct softfp *c, int dbl)
{
    uint64_t quiet = 1ULL << (frac(dbl) - 1);
    return inf(0, dbl) | (c->snan_set ? quiet - 1 : quiet);
}

static int signals(const struct softfp *c, uint64_t a, int dbl)         /* (of a NaN) */
{
    return (int)(a >> (frac(dbl) - 1) & 1) == !!c->snan_set;
}

static struct num open(uint64_t a, int dbl)
{
    int p = frac(dbl), max = 2 * bias(dbl) + 1, e = (int)(a >> p) & max;
    struct num n = { NUM, (int)(a >> (dbl ? 63 : 31)) & 1, e - bias(dbl), (a & ((1ULL << p) - 1)) << (63 - p) };
    if (e == max) {
        n.kind = n.m ? NAN : INF;
    } else if (e) {
        n.m |= 1ULL << 63;
    } else if (!n.m) {
        n.kind = ZERO;
    } else {
        int s = top(n.m);
        n.m <<= s;
        n.e = 1 - bias(dbl) - s;
    }
    return n;
}

/* 1: away from zero; rest: what is cut off, half: the half of the last place */
static int up(int round, int sign, uint64_t rest, uint64_t half, int odd)
{
    switch (round) {
    case SF_NEAREST: return rest > half || (rest == half && odd);
    case SF_UP:      return rest && !sign;
    case SF_DOWN:    return rest && sign;
    }
    return 0;
}

static uint64_t close(struct softfp *c, int sign, int e, uint64_t m, int dbl)
{
    int p = frac(dbl), cut = 63 - p, max = 2 * bias(dbl) + 1, tiny = 0;
    uint64_t s = (uint64_t)sign << (dbl ? 63 : 31), mask = (1ULL << cut) - 1, half = 1ULL << (cut - 1);
    e += bias(dbl);
    if (e <= 0) {                       /* (tiny as rounded with any exponent) */
        tiny = e < 0 || m >> cut != (2ULL << p) - 1 || !up(c->round, sign, m & mask, half, 1);
        if (tiny && c->flush) {
            c->flags |= SF_UNDERFLOW | SF_INEXACT;
            return s;
        }
        m = jam(m, 1 - e);
        e = 1;
    }
    uint64_t rest = m & mask, v = m >> cut;
    if (rest)
        c->flags |= SF_INEXACT;
    if (tiny && (rest || c->tiny_traps))
        c->flags |= SF_UNDERFLOW;
    v += (uint64_t)up(c->round, sign, rest, half, (int)v & 1);
    if (e < max)
        v += (uint64_t)(e - 1) << p;    /* (v's top bit is one more of the exponent's; a carry goes there too) */
    if (e >= max || v >> p >= (uint64_t)max) {
        c->flags |= SF_OVERFLOW | SF_INEXACT;
        int to_inf = c->round == SF_NEAREST || c->round == (sign ? SF_DOWN : SF_UP);
        return s | (inf(0, dbl) - !to_inf);
    }
    return s | v;
}

static uint64_t bad(struct softfp *c, int dbl)
{
    c->flags |= SF_INVALID;
    return default_nan(c, dbl);
}

/* a result when a or b is a NaN: a signalling one is an error, else the first */
static uint64_t of_nans(struct softfp *c, uint64_t a, int a_nan, uint64_t b, int b_nan, int dbl)
{
    if ((a_nan && signals(c, a, dbl)) || (b_nan && signals(c, b, dbl)))
        return bad(c, dbl);
    return a_nan ? a : b;
}

uint64_t sf_add(struct softfp *c, uint64_t a, uint64_t b, int dbl)
{
    struct num x = open(a, dbl), y = open(b, dbl);
    if (x.kind == NAN || y.kind == NAN)
        return of_nans(c, a, x.kind == NAN, b, y.kind == NAN, dbl);
    if (x.kind == INF)
        return y.kind == INF && x.sign != y.sign ? bad(c, dbl) : a;
    if (y.kind == INF)
        return b;
    uint64_t nothing = (uint64_t)(c->round == SF_DOWN) << (dbl ? 63 : 31);
    if (x.kind == ZERO && y.kind == ZERO)
        return x.sign == y.sign ? a : nothing;
    if (x.kind == ZERO)
        return close(c, y.sign, y.e, y.m, dbl);
    if (y.kind == ZERO)
        return close(c, x.sign, x.e, x.m, dbl);
    if (y.e > x.e || (y.e == x.e && y.m > x.m)) {
        struct num t = x;
        x = y;
        y = t;
    }
    uint64_t m = x.m >> 1, n = jam(y.m >> 1, x.e - y.e);
    m = x.sign == y.sign ? m + n : m - n;
    if (!m)
        return nothing;
    int s = top(m);
    return close(c, x.sign, x.e + 1 - s, m << s, dbl);
}

uint64_t sf_mul(struct softfp *c, uint64_t a, uint64_t b, int dbl)
{
    struct num x = open(a, dbl), y = open(b, dbl);
    int sign = x.sign ^ y.sign;
    if (x.kind == NAN || y.kind == NAN)
        return of_nans(c, a, x.kind == NAN, b, y.kind == NAN, dbl);
    if (x.kind == INF || y.kind == INF)
        return x.kind == ZERO || y.kind == ZERO ? bad(c, dbl) : inf(sign, dbl);
    if (x.kind == ZERO || y.kind == ZERO)
        return (uint64_t)sign << (dbl ? 63 : 31);
    uint32_t xh = (uint32_t)(x.m >> 32), xl = (uint32_t)x.m, yh = (uint32_t)(y.m >> 32), yl = (uint32_t)y.m;
    uint64_t ll = (uint64_t)xl * yl, lh = (uint64_t)xl * yh, hl = (uint64_t)xh * yl;
    uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    uint64_t hi = (uint64_t)xh * yh + (lh >> 32) + (hl >> 32) + (mid >> 32), lo = mid << 32 | (uint32_t)ll;
    int e = x.e + y.e + 1;
    if (!(hi >> 63)) {
        hi = hi << 1 | lo >> 63;
        lo <<= 1;
        e--;
    }
    return close(c, sign, e, hi | (lo != 0), dbl);
}

uint64_t sf_div(struct softfp *c, uint64_t a, uint64_t b, int dbl)
{
    struct num x = open(a, dbl), y = open(b, dbl);
    int sign = x.sign ^ y.sign;
    if (x.kind == NAN || y.kind == NAN)
        return of_nans(c, a, x.kind == NAN, b, y.kind == NAN, dbl);
    if (x.kind == INF)
        return y.kind == INF ? bad(c, dbl) : inf(sign, dbl);
    if (y.kind == INF || (x.kind == ZERO && y.kind != ZERO))
        return (uint64_t)sign << (dbl ? 63 : 31);
    if (y.kind == ZERO) {
        if (x.kind == ZERO)
            return bad(c, dbl);
        c->flags |= SF_DIVZERO;
        return inf(sign, dbl);
    }
    uint64_t r = x.m >> 11, d = y.m >> 11, q = 0;       /* (the 11 are zeros) */
    int e = x.e - y.e;
    if (r < d) {
        r <<= 1;
        e--;
    }
    for (int i = 0; i < 64; i++) {
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
        r <<= 1;
    }
    return close(c, sign, e, q | (r != 0), dbl);
}

uint64_t sf_sqrt(struct softfp *c, uint64_t a, int dbl)
{
    struct num x = open(a, dbl);
    if (x.kind == NAN)
        return of_nans(c, a, 1, 0, 0, dbl);
    if (x.kind == ZERO || (x.kind == INF && !x.sign))
        return a;
    if (x.sign)
        return bad(c, dbl);
    uint64_t m = x.e & 1 ? x.m : x.m >> 1, root = 0, r = 0;     /* (from 1 up to 4: two bits, then the fraction) */
    for (int i = 0; i < 60; i++) {
        r = r << 2 | m >> 62;
        m <<= 2;
        uint64_t t = root << 2 | 1;
        root <<= 1;
        if (r >= t) {
            r -= t;
            root |= 1;
        }
    }
    return close(c, 0, (x.e - (x.e & 1)) / 2, root << 4 | (r != 0), dbl);
}

uint64_t sf_convert(struct softfp *c, uint64_t a, int dbl)
{
    struct num x = open(a, !dbl);
    if (x.kind == NAN) {
        uint64_t f = x.m >> (63 - frac(dbl));
        if (signals(c, a, !dbl))
            return bad(c, dbl);
        return f ? inf(x.sign, dbl) | f : default_nan(c, dbl);
    }
    if (x.kind == INF)
        return inf(x.sign, dbl);
    if (x.kind == ZERO)
        return (uint64_t)x.sign << (dbl ? 63 : 31);
    return close(c, x.sign, x.e, x.m, dbl);
}

uint64_t sf_from_int(struct softfp *c, int32_t v, int dbl)
{
    if (!v)
        return 0;
    uint64_t m = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
    int s = top(m);
    return close(c, v < 0, 63 - s, m << s, dbl);
}

int32_t sf_to_int(struct softfp *c, uint64_t a, int dbl)
{
    struct num x = open(a, dbl);
    if (x.kind == ZERO)
        return 0;
    if (x.kind != NUM || x.e > 31) {
        c->flags |= SF_INVALID;
        return 0;
    }
    uint64_t m = jam(x.m, 31 - x.e);    /* 32 bits, and 32 of a fraction */
    uint64_t rest = (uint32_t)m, v = m >> 32;
    v += (uint64_t)up(c->round, x.sign, rest, 1ULL << 31, (int)v & 1);
    if (v > 0x7FFFFFFFULL + (uint64_t)x.sign) {
        c->flags |= SF_INVALID;
        return 0;
    }
    if (rest)
        c->flags |= SF_INEXACT;
    return (int32_t)(x.sign ? 0u - (uint32_t)v : (uint32_t)v);
}

int sf_compare(struct softfp *c, uint64_t a, uint64_t b, int dbl, int signalling)
{
    struct num x = open(a, dbl), y = open(b, dbl);
    if (x.kind == NAN || y.kind == NAN) {
        if (signalling || (x.kind == NAN && signals(c, a, dbl)) || (y.kind == NAN && signals(c, b, dbl)))
            c->flags |= SF_INVALID;
        return SF_UNORDERED;
    }
    if (a == b || (x.kind == ZERO && y.kind == ZERO))
        return SF_EQUAL;
    if (x.sign != y.sign)
        return x.sign ? SF_LESS : SF_GREATER;
    return (a < b) != x.sign ? SF_LESS : SF_GREATER;
}
