/* PNG for the clipboard's images (ticket 0084): the host desktop's programs offer and take image/png, Windows
   programs CF_DIB. Pixels here are 0x00RRGGBB, as NOT's bitmaps have them.
   png_encode: RGB, filter 0, zlib's stored blocks (no compression: the clipboard is local).
   png_decode: any non-interlaced PNG of 1, 2, 4, 8 or 16 bits (grey, RGB, palette, grey+alpha, RGBA), its
   alpha laid over white; inflate whole (stored, fixed and dynamic Huffman blocks). Interlaced (Adam7): 0. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "not.h"

static uint32_t crc_table[256];

static uint32_t crc(const uint8_t *p, size_t n, uint32_t c)
{
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++)
                v = v & 1 ? 0xEDB88320u ^ v >> 1 : v >> 1;
            crc_table[i] = v;
        }
    c = ~c;
    while (n--)
        c = crc_table[(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

static uint32_t rd32be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- encoding ---- */

static uint8_t *chunk(uint8_t *o, const char *type, const uint8_t *data, uint32_t n)
{
    be32(o, n);
    memcpy(o + 4, type, 4);
    if (n)
        memcpy(o + 8, data, n);
    be32(o + 8 + n, crc(o + 4, 4 + (size_t)n, 0));
    return o + 12 + n;
}

uint8_t *png_encode(const uint32_t *px, int w, int h, size_t *out_n)
{
    if (w <= 0 || h <= 0 || (int64_t)w * h > (1 << 26))
        return 0;
    size_t row = 1 + 3 * (size_t)w, raw = row * (size_t)h;
    size_t blocks = (raw + 65534) / 65535, z = 2 + raw + 5 * blocks + 4;
    uint8_t *r = malloc(raw), *zd = malloc(z), *o = r && zd ? malloc(8 + 25 + 12 + z + 12) : 0;
    if (!o) {
        free(r), free(zd);
        return 0;
    }
    for (int y = 0; y < h; y++) {
        uint8_t *d = r + (size_t)y * row;
        *d++ = 0;
        for (int x = 0; x < w; x++) {
            uint32_t v = px[(size_t)y * (size_t)w + (size_t)x];
            *d++ = (uint8_t)(v >> 16), *d++ = (uint8_t)(v >> 8), *d++ = (uint8_t)v;
        }
    }
    uint8_t *q = zd;
    *q++ = 0x78, *q++ = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw;) {
        size_t n = raw - at > 65535 ? 65535 : raw - at;
        *q++ = at + n == raw;
        *q++ = (uint8_t)n, *q++ = (uint8_t)(n >> 8), *q++ = (uint8_t)~n, *q++ = (uint8_t)(~n >> 8);
        memcpy(q, r + at, n);
        for (size_t i = 0; i < n; i++) {
            a = (a + r[at + i]) % 65521;
            b = (b + a) % 65521;
        }
        q += n, at += n;
    }
    be32(q, b << 16 | a);
    q += 4;
    static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
    uint8_t ihdr[13];
    be32(ihdr, (uint32_t)w), be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8, ihdr[9] = 2, ihdr[10] = ihdr[11] = ihdr[12] = 0;
    memcpy(o, sig, 8);
    uint8_t *e = chunk(o + 8, "IHDR", ihdr, 13);
    e = chunk(e, "IDAT", zd, (uint32_t)(q - zd));
    e = chunk(e, "IEND", 0, 0);
    free(r), free(zd);
    *out_n = (size_t)(e - o);
    return o;
}

/* ---- inflate ---- */

struct bits {
    const uint8_t *p, *end;
    uint32_t v;
    int n;
    uint8_t *out;
    size_t on, ocap;
    int bad;
};

static uint32_t getb(struct bits *s, int k)
{
    while (s->n < k) {
        if (s->p >= s->end) {
            s->bad = 1;
            return 0;
        }
        s->v |= (uint32_t)*s->p++ << s->n;
        s->n += 8;
    }
    uint32_t r = s->v & ((1u << k) - 1);
    s->v >>= k, s->n -= k;
    return r;
}

struct huff { uint16_t count[16], sym[320]; };

static int huff_make(struct huff *h, const uint8_t *len, int n)
{
    uint16_t off[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        h->count[len[i]]++;
    h->count[0] = 0;
    off[1] = 0;
    for (int i = 1; i < 15; i++)
        off[i + 1] = off[i] + h->count[i];
    for (int i = 0; i < n; i++)
        if (len[i])
            h->sym[off[len[i]]++] = (uint16_t)i;
    return 0;
}

static int huff_get(struct bits *s, const struct huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)getb(s, 1);
        int c = h->count[l];
        if (code - c < first)
            return h->sym[index + (code - first)];
        index += c, first += c;
        first <<= 1, code <<= 1;
        if (s->bad)
            return -1;
    }
    s->bad = 1;
    return -1;
}

static int put(struct bits *s, uint8_t b)
{
    if (s->on == s->ocap) {
        s->bad = 1;
        return -1;
    }
    s->out[s->on++] = b;
    return 0;
}

static int inflate_block(struct bits *s, const struct huff *lit, const struct huff *dist)
{
    static const uint16_t lb[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
                                     131, 163, 195, 227, 258 };
    static const uint8_t le[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t db[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                     2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t de[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    for (;;) {
        int sym = huff_get(s, lit);
        if (sym < 0 || s->bad)
            return -1;
        if (sym < 256) {
            if (put(s, (uint8_t)sym))
                return -1;
        } else if (sym == 256)
            return 0;
        else {
            sym -= 257;
            if (sym >= 29)
                return -1;
            uint32_t len = lb[sym] + getb(s, le[sym]);
            int d = huff_get(s, dist);
            if (d < 0 || d >= 30)
                return -1;
            uint32_t back = db[d] + getb(s, de[d]);
            if (s->bad || back > s->on)
                return -1;
            while (len--)
                if (put(s, s->out[s->on - back]))
                    return -1;
        }
    }
}

/* zlib data (p, n) into out (cap bytes); the bytes made, -1: bad */
static long inflate_z(const uint8_t *p, size_t n, uint8_t *out, size_t cap)
{
    if (n < 2 || (p[0] & 15) != 8 || ((p[0] << 8) | p[1]) % 31 || (p[1] & 0x20))
        return -1;
    struct bits s = { p + 2, p + n, 0, 0, out, 0, cap, 0 };
    int last;
    do {
        last = (int)getb(&s, 1);
        int type = (int)getb(&s, 2);
        if (s.bad)
            return -1;
        if (type == 0) {
            s.v = 0, s.n = 0;           /* (to a byte) */
            if (s.end - s.p < 4)
                return -1;
            uint32_t len = s.p[0] | (uint32_t)s.p[1] << 8, nlen = s.p[2] | (uint32_t)s.p[3] << 8;
            s.p += 4;
            if ((len ^ 0xFFFF) != nlen || (size_t)(s.end - s.p) < len || s.ocap - s.on < len)
                return -1;
            memcpy(s.out + s.on, s.p, len);
            s.on += len, s.p += len;
        } else if (type == 1) {
            static struct huff fl, fd;
            static int made;
            if (!made) {
                uint8_t l[288], d[30];
                for (int i = 0; i < 288; i++)
                    l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                memset(d, 5, sizeof d);
                huff_make(&fl, l, 288), huff_make(&fd, d, 30);
                made = 1;
            }
            if (inflate_block(&s, &fl, &fd))
                return -1;
        } else if (type == 2) {
            static const uint8_t ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            int hlit = (int)getb(&s, 5) + 257, hdist = (int)getb(&s, 5) + 1, hclen = (int)getb(&s, 4) + 4;
            uint8_t cl[19] = { 0 }, ln[320] = { 0 };
            for (int i = 0; i < hclen; i++)
                cl[ord[i]] = (uint8_t)getb(&s, 3);
            struct huff ch, lh, dh;
            huff_make(&ch, cl, 19);
            for (int i = 0; i < hlit + hdist;) {
                int sym = huff_get(&s, &ch);
                if (sym < 0 || s.bad)
                    return -1;
                if (sym < 16)
                    ln[i++] = (uint8_t)sym;
                else {
                    int rep, val = 0;
                    if (sym == 16) {
                        if (!i)
                            return -1;
                        val = ln[i - 1], rep = 3 + (int)getb(&s, 2);
                    } else if (sym == 17)
                        rep = 3 + (int)getb(&s, 3);
                    else
                        rep = 11 + (int)getb(&s, 7);
                    if (i + rep > hlit + hdist)
                        return -1;
                    while (rep--)
                        ln[i++] = (uint8_t)val;
                }
            }
            huff_make(&lh, ln, hlit), huff_make(&dh, ln + hlit, hdist);
            if (inflate_block(&s, &lh, &dh))
                return -1;
        } else
            return -1;
    } while (!last);
    return (long)s.on;
}

/* ---- decoding ---- */

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

uint32_t *png_decode(const uint8_t *p, size_t n, int *ow, int *oh)
{
    static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
    if (n < 8 + 25 || memcmp(p, sig, 8))
        return 0;
    uint32_t w = 0, h = 0, pal[256], trns[256];
    int depth = 0, ctype = -1, npal = 0;
    for (int i = 0; i < 256; i++)
        trns[i] = 255;
    uint8_t *z = 0;
    size_t zn = 0;
    for (size_t at = 8; at + 12 <= n;) {
        uint32_t len = rd32be(p + at);
        const uint8_t *t = p + at + 4, *d = p + at + 8;
        if (len > n - at - 12)
            break;
        if (!memcmp(t, "IHDR", 4) && len >= 13) {
            w = rd32be(d), h = rd32be(d + 4), depth = d[8], ctype = d[9];
            if (d[10] || d[11] || d[12])    /* (another compression or filter method; interlaced) */
                goto bad;
        } else if (!memcmp(t, "PLTE", 4)) {
            npal = (int)(len / 3 > 256 ? 256 : len / 3);
            for (int i = 0; i < npal; i++)
                pal[i] = (uint32_t)d[3 * i] << 16 | (uint32_t)d[3 * i + 1] << 8 | d[3 * i + 2];
        } else if (!memcmp(t, "tRNS", 4) && ctype == 3) {
            for (uint32_t i = 0; i < len && i < 256; i++)
                trns[i] = d[i];
        } else if (!memcmp(t, "IDAT", 4)) {
            uint8_t *nz = realloc(z, zn + len + 1);
            if (!nz)
                goto bad;
            z = nz;
            memcpy(z + zn, d, len);
            zn += len;
        } else if (!memcmp(t, "IEND", 4))
            break;
        at += 12 + (size_t)len;
    }
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!chans || !w || !h || w > 16384 || h > 16384 || (uint64_t)w * h > (1u << 26) ||
        (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) || (depth < 8 && ctype != 0 && ctype != 3) ||
        (depth == 16 && ctype == 3) || !z)
        goto bad;
    size_t bpp = ((size_t)chans * (size_t)depth + 7) / 8, stride = ((size_t)w * (size_t)chans * (size_t)depth + 7) / 8;
    size_t raw = (stride + 1) * h;
    uint8_t *r = malloc(raw);
    uint32_t *px = r ? malloc((size_t)w * h * 4) : 0;
    if (!px || inflate_z(z, zn, r, raw) != (long)raw) {
        free(r), free(px);
        goto bad;
    }
    free(z);
    for (uint32_t y = 0; y < h; y++) {      /* (the filters undone, in place) */
        uint8_t *row = r + y * (stride + 1), f = row[0], *c = row + 1, *u = y ? r + (y - 1) * (stride + 1) + 1 : 0;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= bpp ? c[i - bpp] : 0, b = u ? u[i] : 0, cc = u && i >= bpp ? u[i - bpp] : 0;
            c[i] = (uint8_t)(c[i] + (f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : f == 4 ? paeth(a, b, cc) : 0));
        }
        for (uint32_t x = 0; x < w; x++) {
            uint32_t rr, gg, bb, al = 255;
            if (depth < 8) {
                int per = 8 / depth, v = c[x / (uint32_t)per] >> ((per - 1 - (int)(x % (uint32_t)per)) * depth) & ((1 << depth) - 1);
                if (ctype == 3) {
                    uint32_t q = v < npal ? pal[v] : 0;
                    rr = q >> 16 & 255, gg = q >> 8 & 255, bb = q & 255, al = trns[v];
                } else
                    rr = gg = bb = (uint32_t)(v * 255 / ((1 << depth) - 1));
            } else {
                const uint8_t *s = c + (size_t)x * bpp;
                int k = depth / 8;          /* (16 bits: the high byte) */
                uint32_t v0 = s[0], v1 = chans > 1 ? s[k] : 0, v2 = chans > 2 ? s[2 * k] : 0, v3 = chans > 3 ? s[3 * k] : 0;
                if (ctype == 0)
                    rr = gg = bb = v0;
                else if (ctype == 3) {
                    uint32_t q = v0 < (uint32_t)npal ? pal[v0] : 0;
                    rr = q >> 16 & 255, gg = q >> 8 & 255, bb = q & 255, al = trns[v0];
                } else if (ctype == 4)
                    rr = gg = bb = v0, al = v1;
                else
                    rr = v0, gg = v1, bb = v2, al = ctype == 6 ? v3 : 255;
            }
            rr = (rr * al + 255 * (255 - al)) / 255, gg = (gg * al + 255 * (255 - al)) / 255, bb = (bb * al + 255 * (255 - al)) / 255;
            px[(size_t)y * w + x] = rr << 16 | gg << 8 | bb;
        }
    }
    free(r);
    *ow = (int)w, *oh = (int)h;
    return px;
bad:
    free(z);
    return 0;
}
