/* Rainyday: the crypto Wi-Fi's WPA needs (lib/wcrypto.h), written from
   the standards: FIPS 180-4 (SHA-1, SHA-256), RFC 2104 (HMAC), RFC 8018
   (PBKDF2), FIPS 197 (AES), NIST SP 800-38B (CMAC), RFC 3610 / SP 800-38C
   (CCM), SP 800-38D (GCM's GHASH), IEEE 802.11 12.5.3 (CCMP). Small and
   plain, not fast: a frame's worth at a time, the hardware's CCMP doing
   the data frames. */
#include "wcrypto.h"
#include "string.h"

static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }
static uint32_t ror(uint32_t v, int n) { return v >> n | v << (32 - n); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void wipe(void *p, size_t n)
{
    volatile uint8_t *q = p;
    while (n--)
        *q++ = 0;
}

/* ---- SHA-1 ---- */
static void sha1_block(uint32_t h[5], const uint8_t *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = be32(b + 4 * i);
    for (int i = 16; i < 80; i++)
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)
            f = (bb & c) | (~bb & d), k = 0x5A827999u;
        else if (i < 40)
            f = bb ^ c ^ d, k = 0x6ED9EBA1u;
        else if (i < 60)
            f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDCu;
        else
            f = bb ^ c ^ d, k = 0xCA62C1D6u;
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rol(bb, 30), bb = a, a = t;
    }
    h[0] += a, h[1] += bb, h[2] += c, h[3] += d, h[4] += e;
}

void sha1_init(struct sha1 *s)
{
    static const uint32_t iv[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    memcpy(s->h, iv, sizeof iv);
    s->n = 0;
}

void sha1_update(struct sha1 *s, const void *p, size_t n)
{
    const uint8_t *q = p;
    while (n) {
        size_t at = (size_t)(s->n & 63), k = 64 - at < n ? 64 - at : n;
        memcpy(s->buf + at, q, k);
        s->n += k, q += k, n -= k;
        if ((s->n & 63) == 0)
            sha1_block(s->h, s->buf);
    }
}

/* both hashes' padding: 0x80, zeros, the length in bits, big-endian */
static void pad(uint64_t n, uint8_t tail[72], size_t *tl)
{
    size_t at = (size_t)(n & 63), k = at < 56 ? 56 - at : 120 - at;
    memset(tail, 0, 72);
    tail[0] = 0x80;
    uint64_t bits = n * 8;
    for (int i = 0; i < 8; i++)
        tail[k + (size_t)i] = (uint8_t)(bits >> (56 - 8 * i));
    *tl = k + 8;
}

void sha1_final(struct sha1 *s, uint8_t out[20])
{
    uint8_t tail[72];
    size_t tl;
    pad(s->n, tail, &tl);
    sha1_update(s, tail, tl);
    for (int i = 0; i < 5; i++)
        put_be32(out + 4 * i, s->h[i]);
    wipe(s, sizeof *s);
}

/* ---- SHA-256 ---- */
static const uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static void sha256_block(uint32_t h[8], const uint8_t *b)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = be32(b + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
        hh = g, g = f, f = e, e = d + t1, d = c, c = bb, bb = a, a = t1 + t2;
    }
    h[0] += a, h[1] += bb, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
}

void sha256_init(struct sha256 *s)
{
    static const uint32_t iv[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    memcpy(s->h, iv, sizeof iv);
    s->n = 0;
}

void sha256_update(struct sha256 *s, const void *p, size_t n)
{
    const uint8_t *q = p;
    while (n) {
        size_t at = (size_t)(s->n & 63), k = 64 - at < n ? 64 - at : n;
        memcpy(s->buf + at, q, k);
        s->n += k, q += k, n -= k;
        if ((s->n & 63) == 0)
            sha256_block(s->h, s->buf);
    }
}

void sha256_final(struct sha256 *s, uint8_t out[32])
{
    uint8_t tail[72];
    size_t tl;
    pad(s->n, tail, &tl);
    sha256_update(s, tail, tl);
    for (int i = 0; i < 8; i++)
        put_be32(out + 4 * i, s->h[i]);
    wipe(s, sizeof *s);
}

void sha256_vector(size_t n, const uint8_t *addr[], const size_t *len, uint8_t out[32])
{
    struct sha256 s;
    sha256_init(&s);
    for (size_t i = 0; i < n; i++)
        sha256_update(&s, addr[i], len[i]);
    sha256_final(&s, out);
}

/* ---- HMAC: one of the two hashes ---- */
union hctx { struct sha1 s1; struct sha256 s256; };

static void h_init(union hctx *c, int big) { if (big) sha256_init(&c->s256); else sha1_init(&c->s1); }
static void h_update(union hctx *c, int big, const void *p, size_t n)
{
    if (big)
        sha256_update(&c->s256, p, n);
    else
        sha1_update(&c->s1, p, n);
}
static void h_final(union hctx *c, int big, uint8_t *out) { if (big) sha256_final(&c->s256, out); else sha1_final(&c->s1, out); }

static void hmac_vector(int big, const uint8_t *key, size_t key_len, size_t n, const uint8_t *addr[],
                        const size_t *len, uint8_t *mac)
{
    size_t hl = big ? 32 : 20;
    uint8_t k[64], kh[32], pad_[64];
    union hctx c;
    memset(k, 0, sizeof k);
    if (key_len > 64) {                 /* (a long key: its hash) */
        h_init(&c, big);
        h_update(&c, big, key, key_len);
        h_final(&c, big, kh);
        memcpy(k, kh, hl);
    } else {
        memcpy(k, key, key_len);
    }
    for (int i = 0; i < 64; i++)
        pad_[i] = k[i] ^ 0x36;
    h_init(&c, big);
    h_update(&c, big, pad_, 64);
    for (size_t i = 0; i < n; i++)
        h_update(&c, big, addr[i], len[i]);
    h_final(&c, big, kh);
    for (int i = 0; i < 64; i++)
        pad_[i] = k[i] ^ 0x5c;
    h_init(&c, big);
    h_update(&c, big, pad_, 64);
    h_update(&c, big, kh, hl);
    h_final(&c, big, mac);
    wipe(k, sizeof k);
    wipe(kh, sizeof kh);
    wipe(pad_, sizeof pad_);
}

void hmac_sha1_vector(const uint8_t *key, size_t key_len, size_t n, const uint8_t *addr[], const size_t *len,
                      uint8_t mac[20])
{
    hmac_vector(0, key, key_len, n, addr, len, mac);
}

void hmac_sha256_vector(const uint8_t *key, size_t key_len, size_t n, const uint8_t *addr[], const size_t *len,
                        uint8_t mac[32])
{
    hmac_vector(1, key, key_len, n, addr, len, mac);
}

void pbkdf2_sha1(const char *pass, const uint8_t *ssid, size_t ssid_len, int iterations, uint8_t *buf, size_t buflen)
{
    size_t pl = strlen(pass);
    const uint8_t *key = (const uint8_t *)pass;
    for (uint32_t blk = 1; buflen; blk++) {
        uint8_t cnt[4], u[20], t[20];
        put_be32(cnt, blk);
        const uint8_t *a[2] = { ssid, cnt };
        size_t l[2] = { ssid_len, 4 };
        hmac_sha1_vector(key, pl, 2, a, l, u);
        memcpy(t, u, 20);
        for (int i = 1; i < iterations; i++) {
            const uint8_t *a1[1] = { u };
            size_t l1[1] = { 20 };
            hmac_sha1_vector(key, pl, 1, a1, l1, u);
            for (int j = 0; j < 20; j++)
                t[j] ^= u[j];
        }
        size_t k = buflen < 20 ? buflen : 20;
        memcpy(buf, t, k);
        buf += k, buflen -= k;
        wipe(u, sizeof u);
        wipe(t, sizeof t);
    }
}

/* ---- AES-128 ---- */
static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t inv_sbox[256];

static uint8_t xt(uint8_t v) { return (uint8_t)(v << 1 ^ (v & 0x80 ? 0x1b : 0)); }

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b) {
        if (b & 1)
            r ^= a;
        a = xt(a);
        b >>= 1;
    }
    return r;
}

void aes128_init(struct aes128 *a, const uint8_t key[16])
{
    if (!inv_sbox[0]) {                 /* (inv_sbox[0x63] is 0: [0] is 0x52 once made) */
        for (int i = 0; i < 256; i++)
            inv_sbox[sbox[i]] = (uint8_t)i;
    }
    memcpy(a->rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, a->rk + i - 4, 4);
        if (i % 16 == 0) {
            uint8_t f = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[f];
            rcon = xt(rcon);
        }
        for (int j = 0; j < 4; j++)
            a->rk[i + j] = a->rk[i + j - 16] ^ t[j];
    }
}

/* the state column by column, as FIPS 197: s[4 * c + r] */
static void shift_rows(uint8_t *s, int inv)
{
    uint8_t t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            t[4 * c + r] = inv ? s[4 * ((c + 4 - r) % 4) + r] : s[4 * ((c + r) % 4) + r];
    memcpy(s, t, 16);
}

void aes128_encrypt(const struct aes128 *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ a->rk[i];
    for (int round = 1; round <= 10; round++) {
        for (int i = 0; i < 16; i++)
            s[i] = sbox[s[i]];
        shift_rows(s, 0);
        if (round != 10)
            for (int c = 0; c < 4; c++) {
                uint8_t *m = s + 4 * c, a0 = m[0], a1 = m[1], a2 = m[2], a3 = m[3];
                uint8_t all = a0 ^ a1 ^ a2 ^ a3;
                m[0] ^= all ^ xt(a0 ^ a1);
                m[1] ^= all ^ xt(a1 ^ a2);
                m[2] ^= all ^ xt(a2 ^ a3);
                m[3] ^= all ^ xt(a3 ^ a0);
            }
        for (int i = 0; i < 16; i++)
            s[i] ^= a->rk[16 * round + i];
    }
    memcpy(out, s, 16);
}

void aes128_decrypt(const struct aes128 *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ a->rk[160 + i];
    for (int round = 9; round >= 0; round--) {
        shift_rows(s, 1);
        for (int i = 0; i < 16; i++)
            s[i] = inv_sbox[s[i]];
        for (int i = 0; i < 16; i++)
            s[i] ^= a->rk[16 * round + i];
        if (round)
            for (int c = 0; c < 4; c++) {
                uint8_t *m = s + 4 * c, a0 = m[0], a1 = m[1], a2 = m[2], a3 = m[3];
                m[0] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                m[1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                m[2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
                m[3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
            }
    }
    memcpy(out, s, 16);
}

int aes128_cbc_encrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t *data, size_t len)
{
    if (len % 16)
        return -1;
    struct aes128 a;
    uint8_t chain[16];
    aes128_init(&a, key);
    memcpy(chain, iv, 16);
    for (size_t o = 0; o < len; o += 16) {
        for (int i = 0; i < 16; i++)
            chain[i] ^= data[o + (size_t)i];
        aes128_encrypt(&a, chain, chain);
        memcpy(data + o, chain, 16);
    }
    wipe(&a, sizeof a);
    return 0;
}

int aes128_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t *data, size_t len)
{
    if (len % 16)
        return -1;
    struct aes128 a;
    uint8_t chain[16], c[16];
    aes128_init(&a, key);
    memcpy(chain, iv, 16);
    for (size_t o = 0; o < len; o += 16) {
        memcpy(c, data + o, 16);
        aes128_decrypt(&a, c, data + o);
        for (int i = 0; i < 16; i++)
            data[o + (size_t)i] ^= chain[i];
        memcpy(chain, c, 16);
    }
    wipe(&a, sizeof a);
    return 0;
}

int aes128_unwrap(const uint8_t kek[16], size_t n, const uint8_t *cipher, uint8_t *plain)
{
    struct aes128 a;
    uint8_t A[8], b[16];
    if (n < 1)
        return -1;
    aes128_init(&a, kek);
    memcpy(A, cipher, 8);
    memmove(plain, cipher + 8, 8 * n);
    for (int j = 5; j >= 0; j--)
        for (size_t i = n; i >= 1; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + i;
            memcpy(b, A, 8);
            for (int k = 0; k < 8; k++)
                b[7 - k] ^= (uint8_t)(t >> (8 * k));
            memcpy(b + 8, plain + 8 * (i - 1), 8);
            aes128_decrypt(&a, b, b);
            memcpy(A, b, 8);
            memcpy(plain + 8 * (i - 1), b + 8, 8);
        }
    wipe(&a, sizeof a);
    uint8_t diff = 0;
    for (int k = 0; k < 8; k++)
        diff |= (uint8_t)(A[k] ^ 0xA6);
    if (diff) {
        wipe(plain, 8 * n);
        return -1;
    }
    return 0;
}

/* ---- CMAC ---- */
static void dbl(uint8_t b[16])          /* times x in GF(2^128), CMAC's order */
{
    uint8_t carry = b[0] & 0x80;
    for (int i = 0; i < 15; i++)
        b[i] = (uint8_t)(b[i] << 1 | b[i + 1] >> 7);
    b[15] = (uint8_t)(b[15] << 1 ^ (carry ? 0x87 : 0));
}

void aes128_cmac(const uint8_t key[16], const uint8_t *data, size_t len, uint8_t mac[16])
{
    struct aes128 a;
    uint8_t k[16] = { 0 }, x[16] = { 0 };
    aes128_init(&a, key);
    aes128_encrypt(&a, k, k);
    dbl(k);                             /* K1 */
    size_t full = len && len % 16 == 0 ? len / 16 - 1 : len / 16;
    for (size_t b = 0; b < full; b++) {
        for (int i = 0; i < 16; i++)
            x[i] ^= data[16 * b + (size_t)i];
        aes128_encrypt(&a, x, x);
    }
    size_t rest = len - 16 * full;      /* 1..16, or 0 for an empty message */
    uint8_t last[16] = { 0 };
    memcpy(last, data + 16 * full, rest);
    if (rest < 16) {
        last[rest] = 0x80;
        dbl(k);                         /* K2 */
    }
    for (int i = 0; i < 16; i++)
        x[i] ^= last[i] ^ k[i];
    aes128_encrypt(&a, x, mac);
    wipe(&a, sizeof a);
    wipe(k, sizeof k);
}

/* ---- CCM (L = 2) ---- */
static void ccm_mac(const struct aes128 *a, const uint8_t nonce[13], size_t M, const uint8_t *plain, size_t len,
                    const uint8_t *aad, size_t aad_len, uint8_t x[16])
{
    uint8_t b[16];
    b[0] = (uint8_t)((aad_len ? 0x40 : 0) | ((M - 2) / 2) << 3 | (2 - 1));
    memcpy(b + 1, nonce, 13);
    b[14] = (uint8_t)(len >> 8);
    b[15] = (uint8_t)len;
    aes128_encrypt(a, b, x);
    if (aad_len) {                      /* (aad under 0xFF00 bytes: two bytes of length) */
        uint8_t blk[16] = { 0 };
        blk[0] = (uint8_t)(aad_len >> 8);
        blk[1] = (uint8_t)aad_len;
        size_t at = 2, i = 0;
        while (i < aad_len) {
            blk[at++] = aad[i++];
            if (at == 16 || i == aad_len) {
                for (int j = 0; j < 16; j++)
                    x[j] ^= blk[j];
                aes128_encrypt(a, x, x);
                memset(blk, 0, 16);
                at = 0;
            }
        }
    }
    for (size_t o = 0; o < len; o += 16) {
        size_t k = len - o < 16 ? len - o : 16;
        for (size_t j = 0; j < k; j++)
            x[j] ^= plain[o + j];
        aes128_encrypt(a, x, x);
    }
}

static void ccm_ctr(const struct aes128 *a, const uint8_t nonce[13], uint16_t i, uint8_t out[16])
{
    uint8_t ctr[16];
    ctr[0] = 2 - 1;
    memcpy(ctr + 1, nonce, 13);
    ctr[14] = (uint8_t)(i >> 8);
    ctr[15] = (uint8_t)i;
    aes128_encrypt(a, ctr, out);
}

static void ccm_crypt(const struct aes128 *a, const uint8_t nonce[13], const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t s[16];
    for (size_t o = 0, i = 1; o < len; o += 16, i++) {
        ccm_ctr(a, nonce, (uint16_t)i, s);
        size_t k = len - o < 16 ? len - o : 16;
        for (size_t j = 0; j < k; j++)
            out[o + j] = in[o + j] ^ s[j];
    }
}

int aes128_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13], size_t M, const uint8_t *plain, size_t len,
                       const uint8_t *aad, size_t aad_len, uint8_t *crypt, uint8_t *auth)
{
    if (M < 4 || M > 16 || (M & 1) || len > 0xFFFF || aad_len >= 0xFF00)
        return -1;
    struct aes128 a;
    uint8_t x[16], s0[16];
    aes128_init(&a, key);
    ccm_mac(&a, nonce, M, plain, len, aad, aad_len, x);
    ccm_crypt(&a, nonce, plain, len, crypt);
    ccm_ctr(&a, nonce, 0, s0);
    for (size_t j = 0; j < M; j++)
        auth[j] = x[j] ^ s0[j];
    wipe(&a, sizeof a);
    return 0;
}

int aes128_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13], size_t M, const uint8_t *crypt, size_t len,
                       const uint8_t *aad, size_t aad_len, const uint8_t *auth, uint8_t *plain)
{
    if (M < 4 || M > 16 || (M & 1) || len > 0xFFFF || aad_len >= 0xFF00)
        return -1;
    struct aes128 a;
    uint8_t x[16], s0[16], diff = 0;
    aes128_init(&a, key);
    ccm_crypt(&a, nonce, crypt, len, plain);
    ccm_mac(&a, nonce, M, plain, len, aad, aad_len, x);
    ccm_ctr(&a, nonce, 0, s0);
    for (size_t j = 0; j < M; j++)
        diff |= (uint8_t)(x[j] ^ s0[j] ^ auth[j]);
    wipe(&a, sizeof a);
    if (diff) {
        wipe(plain, len);
        return -1;
    }
    return 0;
}

/* ---- GMAC ---- */
static void gf_mul(uint8_t x[16], const uint8_t h[16])    /* x = x * h, GCM's bit order */
{
    uint8_t z[16] = { 0 }, v[16];
    memcpy(v, h, 16);
    for (int i = 0; i < 128; i++) {
        if (x[i / 8] >> (7 - i % 8) & 1)
            for (int j = 0; j < 16; j++)
                z[j] ^= v[j];
        uint8_t lsb = v[15] & 1;
        for (int j = 15; j > 0; j--)
            v[j] = (uint8_t)(v[j] >> 1 | v[j - 1] << 7);
        v[0] >>= 1;
        if (lsb)
            v[0] ^= 0xe1;
    }
    memcpy(x, z, 16);
}

static void ghash(const uint8_t h[16], uint8_t y[16], const uint8_t *p, size_t n)
{
    for (size_t o = 0; o < n; o += 16) {
        size_t k = n - o < 16 ? n - o : 16;
        for (size_t j = 0; j < k; j++)
            y[j] ^= p[o + j];
        gf_mul(y, h);
    }
}

static void ghash_lens(const uint8_t h[16], uint8_t y[16], uint64_t a_bits, uint64_t c_bits)
{
    uint8_t l[16];
    for (int i = 0; i < 8; i++) {
        l[i] = (uint8_t)(a_bits >> (56 - 8 * i));
        l[8 + i] = (uint8_t)(c_bits >> (56 - 8 * i));
    }
    ghash(h, y, l, 16);
}

void aes128_gmac(const uint8_t key[16], const uint8_t *iv, size_t iv_len, const uint8_t *aad, size_t aad_len,
                 uint8_t tag[16])
{
    struct aes128 a;
    uint8_t h[16] = { 0 }, j0[16] = { 0 }, s[16] = { 0 };
    aes128_init(&a, key);
    aes128_encrypt(&a, h, h);
    if (iv_len == 12) {
        memcpy(j0, iv, 12);
        j0[15] = 1;
    } else {
        ghash(h, j0, iv, iv_len);
        ghash_lens(h, j0, 0, (uint64_t)iv_len * 8);
    }
    ghash(h, s, aad, aad_len);
    ghash_lens(h, s, (uint64_t)aad_len * 8, 0);
    aes128_encrypt(&a, j0, j0);
    for (int i = 0; i < 16; i++)
        tag[i] = s[i] ^ j0[i];
    wipe(&a, sizeof a);
    wipe(h, sizeof h);
}

/* ---- CCMP ---- */
#define FC_TODS     0x0100
#define FC_FROMDS   0x0200
#define FC_RETRY    0x0800
#define FC_PWRMGT   0x1000
#define FC_MOREDATA 0x2000
#define FC_PROTECTED 0x4000
#define FC_ORDER    0x8000

/* the AAD and nonce from the 802.11 header and the CCMP header (h8) */
static size_t ccmp_aad_nonce(const uint8_t *hdr, const uint8_t *h8, uint8_t aad[30], uint8_t nonce[13])
{
    uint16_t fc = (uint16_t)(hdr[0] | hdr[1] << 8);
    int type = fc >> 2 & 3, stype = fc >> 4 & 15;
    int addr4 = (fc & (FC_TODS | FC_FROMDS)) == (FC_TODS | FC_FROMDS), qos = 0;
    nonce[0] = 0;
    if (type == 2) {                    /* data */
        fc &= (uint16_t)~0x0070;        /* (the subtype's bits 4..6 masked) */
        if (stype & 8) {
            qos = 1;
            fc &= (uint16_t)~FC_ORDER;
            nonce[0] = hdr[24 + (addr4 ? 6 : 0)] & 0x0f;
        }
    } else if (type == 0) {
        nonce[0] |= 0x10;               /* management */
    }
    fc &= (uint16_t)~(FC_RETRY | FC_PWRMGT | FC_MOREDATA);
    fc |= FC_PROTECTED;
    aad[0] = (uint8_t)fc;
    aad[1] = (uint8_t)(fc >> 8);
    memcpy(aad + 2, hdr + 4, 18);       /* addr1..3 */
    aad[20] = hdr[22] & 0x0f;           /* the sequence number masked, the fragment number kept */
    aad[21] = 0;
    size_t n = 22;
    if (addr4) {
        memcpy(aad + n, hdr + 24, 6);
        n += 6;
    }
    if (qos) {
        aad[n++] = hdr[24 + (addr4 ? 6 : 0)] & 0x0f;   /* (TID only: bits 4..7 masked, SPP off) */
        aad[n++] = 0;
    }
    memcpy(nonce + 1, hdr + 10, 6);     /* addr2 */
    nonce[7] = h8[7];                   /* PN5 .. PN0 */
    nonce[8] = h8[6];
    nonce[9] = h8[5];
    nonce[10] = h8[4];
    nonce[11] = h8[1];
    nonce[12] = h8[0];
    return n;
}

size_t ccmp_seal(const uint8_t tk[16], const uint8_t *frame, size_t len, size_t hdrlen, const uint8_t pn[6],
                 int keyid, uint8_t *out)
{
    if (len < hdrlen || hdrlen < 24 || hdrlen > 32)
        return 0;
    size_t plen = len - hdrlen;
    uint8_t aad[30], nonce[13];
    memcpy(out, frame, hdrlen);
    out[1] |= FC_PROTECTED >> 8;
    uint8_t *h8 = out + hdrlen;
    h8[0] = pn[5];
    h8[1] = pn[4];
    h8[2] = 0;
    h8[3] = (uint8_t)(0x20 | keyid << 6);  /* ExtIV */
    h8[4] = pn[3];
    h8[5] = pn[2];
    h8[6] = pn[1];
    h8[7] = pn[0];
    size_t al = ccmp_aad_nonce(out, h8, aad, nonce);
    if (aes128_ccm_encrypt(tk, nonce, 8, frame + hdrlen + 8, plen, aad, al, h8 + 8, h8 + 8 + plen) < 0)
        return 0;
    return hdrlen + 8 + plen + 8;
}

long ccmp_open(const uint8_t tk[16], const uint8_t *hdr, const uint8_t *data, size_t data_len, int espnow,
               uint8_t *out)
{
    if (espnow || data_len < 16)
        return -1;                      /* (ESP-NOW's MIC-less variant: not here) */
    uint8_t aad[30], nonce[13];
    size_t mlen = data_len - 16;
    size_t al = ccmp_aad_nonce(hdr, data, aad, nonce);
    if (aes128_ccm_decrypt(tk, nonce, 8, data + 8, mlen, aad, al, data + 8 + mlen, out) < 0)
        return -1;
    return (long)mlen;
}
