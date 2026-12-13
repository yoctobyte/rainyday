/* NOT's deflate encoder (ticket 0143): zlib's stream format, for printed PDFs' /FlateDecode images.
   LZ77 over a 32 KiB window (hash chains of 3-byte strings, greedy, the longest of up to MAXCHAIN candidates),
   then each block of up to NTOK tokens in dynamic Huffman codes (RFC 1951 3.2.7), the codes length-limited by
   halving the counts until they fit. Output grows in memory; the caller writes it out. */
#include <stdlib.h>
#include <string.h>
#include "nt_deflate.h"

#define WSIZE 32768
#define WMASK (WSIZE - 1)
#define MINMATCH 3
#define MAXMATCH 258
#define LOOKAHEAD (MAXMATCH + MINMATCH + 1)
#define MAXDIST (WSIZE - LOOKAHEAD)
#define HBITS 15
#define HSIZE (1 << HBITS)
#define MAXCHAIN 64
#define NTOK 32768
#define NIL (-1)

struct zdef {
    uint8_t win[2 * WSIZE];
    int32_t head[HSIZE], prev[WSIZE];   /* (positions in win; NIL: none) */
    int32_t pos, avail;                 /* the next byte to encode; bytes in win from pos on */
    uint16_t lit[NTOK], dst[NTOK];      /* tokens: a literal (dst 0) or a length 3..258 at dst 1..32768 */
    int ntok;
    uint32_t a1, a2;                    /* Adler-32 */
    uint8_t *out;
    size_t n, cap;
    uint64_t bits;
    int nbits, bad;
};

static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67,
                                    83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t lextra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5,
                                    5, 5, 0 };
static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dextra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11,
                                    11, 12, 12, 13, 13 };
static const uint8_t clorder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

static int lcode(int len)               /* 0..28: the length's code less 257 */
{
    int c = 28;
    while (lbase[c] > len)
        c--;
    return c;
}

static int dcode(int d)
{
    int c = 29;
    while (dbase[c] > d)
        c--;
    return c;
}

static void put_byte(struct zdef *z, uint8_t b)
{
    if (z->bad)
        return;
    if (z->n == z->cap) {
        size_t c = z->cap ? z->cap * 2 : 65536;
        uint8_t *q = realloc(z->out, c);
        if (!q) {
            z->bad = 1;
            return;
        }
        z->out = q, z->cap = c;
    }
    z->out[z->n++] = b;
}

static void put_bits(struct zdef *z, uint32_t v, int n)    /* (deflate's order: the least significant bit first) */
{
    z->bits |= (uint64_t)v << z->nbits;
    z->nbits += n;
    while (z->nbits >= 8) {
        put_byte(z, (uint8_t)z->bits);
        z->bits >>= 8;
        z->nbits -= 8;
    }
}

/* Huffman code lengths for counts f[0..n), none longer than maxbits; at least two symbols get a code (a decoder
   wants a complete code), so a lone symbol gets a partner */
static void lengths(const uint32_t *f0, int n, int maxbits, uint8_t *len)
{
    uint32_t f[286];
    int used = 0;
    for (int i = 0; i < n; i++)
        f[i] = f0[i], used += f[i] != 0;
    for (int i = 0; used < 2 && i < n; i++)
        if (!f[i])
            f[i] = 1, used++;
    for (;;) {
        /* nodes 0..n-1 the symbols, n.. the joined ones; a simple O(n^2) build: n is 286 at most */
        uint64_t w[2 * 286];
        int par[2 * 286], live[2 * 286], nn = n;
        for (int i = 0; i < n; i++)
            w[i] = f[i], par[i] = -1, live[i] = f[i] != 0;
        for (int k = 1; k < used; k++) {
            int a = -1, b = -1;
            for (int i = 0; i < nn; i++) {
                if (!live[i])
                    continue;
                if (a < 0 || w[i] < w[a])
                    b = a, a = i;
                else if (b < 0 || w[i] < w[b])
                    b = i;
            }
            w[nn] = w[a] + w[b], par[nn] = -1, live[nn] = 1;
            par[a] = par[b] = nn, live[a] = live[b] = 0;
            nn++;
        }
        int maxl = 0;
        for (int i = 0; i < n; i++) {
            int l = 0;
            if (f[i])
                for (int j = i; par[j] >= 0; j = par[j])
                    l++;
            len[i] = (uint8_t)l;
            if (l > maxl)
                maxl = l;
        }
        if (maxl <= maxbits)
            return;
        for (int i = 0; i < n; i++)     /* too deep: flatten the counts, keep every symbol */
            if (f[i])
                f[i] = (f[i] >> 1) | 1;
    }
}

/* canonical codes (RFC 1951 3.2.2), bit-reversed for put_bits */
static void codes(const uint8_t *len, int n, uint16_t *code)
{
    int count[16] = { 0 }, next[16];
    for (int i = 0; i < n; i++)
        count[len[i]]++;
    count[0] = 0;
    int c = 0;
    for (int b = 1; b < 16; b++) {
        c = (c + count[b - 1]) << 1;
        next[b] = c;
    }
    for (int i = 0; i < n; i++) {
        int l = len[i];
        if (!l)
            continue;
        int v = next[l]++, r = 0;
        for (int k = 0; k < l; k++)
            r = (r << 1) | ((v >> k) & 1);
        code[i] = (uint16_t)r;
    }
}

static void block(struct zdef *z, int last)
{
    uint32_t lf[286] = { 0 }, df[30] = { 0 };
    for (int i = 0; i < z->ntok; i++) {
        if (!z->dst[i])
            lf[z->lit[i]]++;
        else
            lf[257 + lcode(z->lit[i])]++, df[dcode(z->dst[i])]++;
    }
    lf[256] = 1;
    uint8_t ll[286], dl[30];
    uint16_t lc[286], dc[30];
    lengths(lf, 286, 15, ll);
    lengths(df, 30, 15, dl);
    codes(ll, 286, lc);
    codes(dl, 30, dc);
    int hlit = 286, hdist = 30;
    while (hlit > 257 && !ll[hlit - 1])
        hlit--;
    while (hdist > 1 && !dl[hdist - 1])
        hdist--;
    /* the code lengths, run-length coded: 16 the previous one 3-6 times, 17 zeros 3-10, 18 zeros 11-138 */
    uint8_t seq[286 + 30], rs[286 + 30], rx[286 + 30];
    int ns = 0, nr = 0;
    for (int i = 0; i < hlit; i++)
        seq[ns++] = ll[i];
    for (int i = 0; i < hdist; i++)
        seq[ns++] = dl[i];
    for (int i = 0; i < ns;) {
        int r = 1;
        while (i + r < ns && seq[i + r] == seq[i])
            r++;
        if (!seq[i] && r >= 3) {
            int k = r > 138 ? 138 : r;
            if (k >= 11)
                rs[nr] = 18, rx[nr++] = (uint8_t)(k - 11);
            else
                rs[nr] = 17, rx[nr++] = (uint8_t)(k - 3);
            i += k;
        } else if (seq[i] && r >= 4) {  /* the length once, then 16 for the next 3..6 */
            rs[nr] = seq[i], rx[nr++] = 0;
            int k = r - 1 > 6 ? 6 : r - 1;
            rs[nr] = 16, rx[nr++] = (uint8_t)(k - 3);
            i += 1 + k;
        } else {
            rs[nr] = seq[i], rx[nr++] = 0;
            i++;
        }
    }
    uint32_t cf[19] = { 0 };
    for (int i = 0; i < nr; i++)
        cf[rs[i]]++;
    uint8_t cl[19];
    uint16_t cc[19];
    lengths(cf, 19, 7, cl);
    codes(cl, 19, cc);
    int hclen = 19;
    while (hclen > 4 && !cl[clorder[hclen - 1]])
        hclen--;
    put_bits(z, last ? 1 : 0, 1);
    put_bits(z, 2, 2);                  /* (dynamic Huffman codes) */
    put_bits(z, (uint32_t)(hlit - 257), 5);
    put_bits(z, (uint32_t)(hdist - 1), 5);
    put_bits(z, (uint32_t)(hclen - 4), 4);
    for (int i = 0; i < hclen; i++)
        put_bits(z, cl[clorder[i]], 3);
    for (int i = 0; i < nr; i++) {
        put_bits(z, cc[rs[i]], cl[rs[i]]);
        if (rs[i] == 16)
            put_bits(z, rx[i], 2);
        else if (rs[i] == 17)
            put_bits(z, rx[i], 3);
        else if (rs[i] == 18)
            put_bits(z, rx[i], 7);
    }
    for (int i = 0; i < z->ntok; i++) {
        if (!z->dst[i]) {
            put_bits(z, lc[z->lit[i]], ll[z->lit[i]]);
            continue;
        }
        int l = z->lit[i], c = lcode(l), d = z->dst[i], e = dcode(d);
        put_bits(z, lc[257 + c], ll[257 + c]);
        if (lextra[c])
            put_bits(z, (uint32_t)(l - lbase[c]), lextra[c]);
        put_bits(z, dc[e], dl[e]);
        if (dextra[e])
            put_bits(z, (uint32_t)(d - dbase[e]), dextra[e]);
    }
    put_bits(z, lc[256], ll[256]);
    z->ntok = 0;
}

static void token(struct zdef *z, int lit, int dist)
{
    z->lit[z->ntok] = (uint16_t)lit;
    z->dst[z->ntok] = (uint16_t)dist;
    if (++z->ntok == NTOK)
        block(z, 0);
}

static uint32_t hash(const uint8_t *p)
{
    return (((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ p[2]) & (HSIZE - 1);
}

static void insert(struct zdef *z, int32_t p)
{
    uint32_t h = hash(z->win + p);
    z->prev[p & WMASK] = z->head[h];
    z->head[h] = p;
}

/* encode from pos while at least `keep` bytes are ahead (all of them at the end: keep 0) */
static void encode(struct zdef *z, int32_t keep)
{
    while (z->avail > keep) {
        int best = 0, bdist = 0;
        if (z->avail >= MINMATCH) {
            int32_t limit = z->pos > MAXDIST ? z->pos - MAXDIST : 0;
            int maxl = z->avail < MAXMATCH ? z->avail : MAXMATCH;
            const uint8_t *s = z->win + z->pos;
            int32_t c = z->head[hash(s)];
            for (int k = 0; k < MAXCHAIN && c != NIL && c >= limit && c < z->pos; k++) {
                const uint8_t *t = z->win + c;
                if (t[best] == s[best] && t[0] == s[0]) {
                    int l = 0;
                    while (l < maxl && t[l] == s[l])
                        l++;
                    if (l > best) {
                        best = l, bdist = z->pos - c;
                        if (l == maxl)
                            break;
                    }
                }
                int32_t nx = z->prev[c & WMASK];
                if (nx >= c)            /* (an entry the window has overwritten) */
                    break;
                c = nx;
            }
        }
        if (best >= MINMATCH) {
            token(z, best, bdist);
            for (int i = 0; i < best; i++, z->pos++, z->avail--)
                if (z->avail >= MINMATCH)
                    insert(z, z->pos);
        } else {
            token(z, z->win[z->pos], 0);
            if (z->avail >= MINMATCH)
                insert(z, z->pos);
            z->pos++, z->avail--;
        }
    }
}

static void slide(struct zdef *z)       /* the window's upper half down: positions less WSIZE */
{
    memmove(z->win, z->win + WSIZE, WSIZE);
    z->pos -= WSIZE;
    for (int i = 0; i < HSIZE; i++)
        z->head[i] = z->head[i] >= WSIZE ? z->head[i] - WSIZE : NIL;
    for (int i = 0; i < WSIZE; i++)
        z->prev[i] = z->prev[i] >= WSIZE ? z->prev[i] - WSIZE : NIL;
}

struct zdef *zdef_new(void)
{
    struct zdef *z = calloc(1, sizeof *z);
    if (!z)
        return 0;
    for (int i = 0; i < HSIZE; i++)
        z->head[i] = NIL;
    for (int i = 0; i < WSIZE; i++)
        z->prev[i] = NIL;
    z->a1 = 1;
    put_byte(z, 0x78);                  /* (zlib: deflate, a 32 KiB window; 0x9C: the check bits) */
    put_byte(z, 0x9C);
    return z->bad ? (zdef_free(z), (struct zdef *)0) : z;
}

int zdef_write(struct zdef *z, const uint8_t *p, size_t n)
{
    if (!z || z->bad)
        return -1;
    for (size_t i = 0; i < n; i++) {    /* Adler-32, its sums kept small often enough */
        z->a1 += p[i], z->a2 += z->a1;
        if ((i & 4095) == 4095)
            z->a1 %= 65521, z->a2 %= 65521;
    }
    z->a1 %= 65521, z->a2 %= 65521;
    while (n) {
        if (z->pos + z->avail == 2 * WSIZE) {
            encode(z, LOOKAHEAD);
            if (z->pos >= WSIZE)
                slide(z);
        }
        size_t room = (size_t)(2 * WSIZE - (z->pos + z->avail)), k = n < room ? n : room;
        memcpy(z->win + z->pos + z->avail, p, k);
        z->avail += (int32_t)k, p += k, n -= k;
    }
    return z->bad ? -1 : 0;
}

int zdef_end(struct zdef *z, uint8_t **out, size_t *n)
{
    if (!z || z->bad)
        return -1;
    encode(z, 0);
    block(z, 1);
    if (z->nbits)
        put_bits(z, 0, 8 - z->nbits);
    uint32_t ad = (z->a2 << 16) | z->a1;
    for (int i = 3; i >= 0; i--)
        put_byte(z, (uint8_t)(ad >> (8 * i)));
    if (z->bad)
        return -1;
    *out = z->out, *n = z->n;
    z->out = 0, z->n = z->cap = 0;
    return 0;
}

void zdef_free(struct zdef *z)
{
    if (!z)
        return;
    free(z->out);
    free(z);
}
