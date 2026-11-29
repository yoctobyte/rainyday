/* Rainyday: LZ4's block format (lib/lz.h). A sequence is a token (high
   nibble: literals, low: the match's length - 4; 15 means more bytes
   follow, each added, until one under 255), the literals, a 16-bit
   little-endian offset back, the match's extra length bytes. The last
   sequence is literals only; the last 5 bytes are always literals and a
   match starts at least 12 bytes before the end, as LZ4's rules have it.
   One hash table of 4-byte prefixes: fast, not the densest. */
#include "lz.h"
#include "string.h"

#define MINMATCH    4
#define LASTLITERALS 5
#define MFLIMIT     12

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t hash(uint32_t v)
{
    return (v * 2654435761u) >> (32 - LZ_HASH_BITS);
}

/* a length's extra bytes (after the nibble's 15) */
static int put_len(uint8_t **o, const uint8_t *end, uint32_t len)
{
    while (len >= 255) {
        if (*o >= end)
            return -1;
        *(*o)++ = 255;
        len -= 255;
    }
    if (*o >= end)
        return -1;
    *(*o)++ = (uint8_t)len;
    return 0;
}

static int put_seq(uint8_t **o, const uint8_t *end, const uint8_t *lit, uint32_t nlit, uint32_t off, uint32_t mlen)
{
    if (*o >= end)
        return -1;
    uint8_t *token = (*o)++;
    *token = (uint8_t)((nlit >= 15 ? 15 : nlit) << 4);
    if (nlit >= 15 && put_len(o, end, nlit - 15) < 0)
        return -1;
    if ((uint32_t)(end - *o) < nlit)
        return -1;
    memcpy(*o, lit, nlit);
    *o += nlit;
    if (!mlen)
        return 0;                       /* (the last sequence: literals only) */
    if (end - *o < 2)
        return -1;
    *(*o)++ = (uint8_t)off;
    *(*o)++ = (uint8_t)(off >> 8);
    uint32_t m = mlen - MINMATCH;
    *token |= (uint8_t)(m >= 15 ? 15 : m);
    if (m >= 15 && put_len(o, end, m - 15) < 0)
        return -1;
    return 0;
}

uint32_t lz_compress(struct lz_state *st, const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap)
{
    if (n > 65536)
        return 0;
    uint8_t *o = dst;
    const uint8_t *end = dst + cap;
    uint32_t anchor = 0, i = 0;
    for (int k = 0; k < (1 << LZ_HASH_BITS); k++)
        st->table[k] = 0xFFFF;
    if (n >= MFLIMIT + 1) {
        uint32_t limit = n - MFLIMIT;   /* (a match starts before this) */
        while (i < limit) {
            uint32_t v = read32(src + i), h = hash(v);
            uint32_t cand = st->table[h];
            st->table[h] = (uint16_t)i;
            if (cand == 0xFFFF || cand >= i || i - cand > 65535 || read32(src + cand) != v) {
                i++;
                continue;
            }
            uint32_t mlen = MINMATCH;   /* (it ends LASTLITERALS before the end) */
            while (i + mlen < n - LASTLITERALS && src[cand + mlen] == src[i + mlen])
                mlen++;
            if (put_seq(&o, end, src + anchor, i - anchor, i - cand, mlen) < 0)
                return 0;
            i += mlen;
            anchor = i;
        }
    }
    if (put_seq(&o, end, src + anchor, n - anchor, 0, 0) < 0)
        return 0;
    return (uint32_t)(o - dst);
}

static int get_len(const uint8_t **p, const uint8_t *end, uint32_t *len)
{
    uint8_t b;
    do {
        if (*p >= end)
            return -1;
        b = *(*p)++;
        *len += b;
        if (*len > 65536 + 255)
            return -1;
    } while (b == 255);
    return 0;
}

int lz_decompress(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t want)
{
    const uint8_t *p = src, *end = src + n;
    uint32_t o = 0;
    while (p < end) {
        uint8_t token = *p++;
        uint32_t nlit = token >> 4;
        if (nlit == 15 && get_len(&p, end, &nlit) < 0)
            return -1;
        if (nlit > (uint32_t)(end - p) || nlit > want - o)
            return -1;
        memcpy(dst + o, p, nlit);
        p += nlit;
        o += nlit;
        if (p == end)
            break;                      /* (the last sequence) */
        if (end - p < 2)
            return -1;
        uint32_t off = (uint32_t)p[0] | (uint32_t)p[1] << 8;
        p += 2;
        uint32_t mlen = token & 15;
        if (mlen == 15 && get_len(&p, end, &mlen) < 0)
            return -1;
        mlen += MINMATCH;
        if (off == 0 || off > o || mlen > want - o)
            return -1;
        for (uint32_t k = 0; k < mlen; k++, o++)    /* (byte by byte: it may overlap itself) */
            dst[o] = dst[o - off];
    }
    return o == want ? 0 : -1;
}
