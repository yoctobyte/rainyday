/* Rainyday: the kernel's random numbers, as Linux's random.c makes them,
 * simplified. Entropy goes into an input pool hashed with BLAKE2s: the
 * CPU's RDSEED or RDRAND (at boot and at every reseed), the cycle
 * counter's jitter at boot, the cycle count of every interrupt, the wall
 * clock, what is written to /dev/random. Random bytes come from a
 * ChaCha20 generator keyed from the pool, with fast key erasure: each
 * request ends by replacing the key with the generator's own output, so
 * what it gave out before cannot be worked back to. The key is reseeded
 * from the pool after a minute (sooner while the pool is young).
 */
#include <stdint.h>
#include <stddef.h>
#include "proc.h"
#include "random.h"
#include "cred.h"
#include "errno.h"
#include "uaccess.h"
#include "lib/string.h"
#include "asm/clock.h"

/* ---- BLAKE2s (RFC 7693), 32-byte digests, no key ---- */

static const uint32_t blake2s_iv[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};

static const uint8_t blake2s_sigma[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

static uint32_t rotr32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static uint32_t rotl32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void blake2s_init(struct blake2s *s)
{
    memcpy(s->h, blake2s_iv, sizeof s->h);
    s->h[0] ^= 0x01010000 ^ 32;         /* no key, 32-byte digest */
    s->t = 0;
    s->n = 0;
}

static void blake2s_compress(struct blake2s *s, int last)
{
    uint32_t m[16], v[16];
    for (int i = 0; i < 16; i++)
        m[i] = le32(s->buf + 4 * i);
    for (int i = 0; i < 8; i++) {
        v[i] = s->h[i];
        v[i + 8] = blake2s_iv[i];
    }
    v[12] ^= (uint32_t)s->t;
    v[13] ^= (uint32_t)(s->t >> 32);
    if (last)
        v[14] = ~v[14];
    for (int r = 0; r < 10; r++) {
        const uint8_t *z = blake2s_sigma[r];
        static const uint8_t g[8][4] = {
            { 0, 4, 8, 12 }, { 1, 5, 9, 13 }, { 2, 6, 10, 14 }, { 3, 7, 11, 15 },
            { 0, 5, 10, 15 }, { 1, 6, 11, 12 }, { 2, 7, 8, 13 }, { 3, 4, 9, 14 },
        };
        for (int i = 0; i < 8; i++) {
            int a = g[i][0], b = g[i][1], c = g[i][2], d = g[i][3];
            v[a] = v[a] + v[b] + m[z[2 * i]];
            v[d] = rotr32(v[d] ^ v[a], 16);
            v[c] = v[c] + v[d];
            v[b] = rotr32(v[b] ^ v[c], 12);
            v[a] = v[a] + v[b] + m[z[2 * i + 1]];
            v[d] = rotr32(v[d] ^ v[a], 8);
            v[c] = v[c] + v[d];
            v[b] = rotr32(v[b] ^ v[c], 7);
        }
    }
    for (int i = 0; i < 8; i++)
        s->h[i] ^= v[i] ^ v[i + 8];
}

void blake2s_update(struct blake2s *s, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n) {
        if (s->n == 64) {               /* full, and more follows: not the last */
            s->t += 64;
            blake2s_compress(s, 0);
            s->n = 0;
        }
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, k);
        s->n += k;
        p += k;
        n -= k;
    }
}

void blake2s_final(struct blake2s *s, uint8_t out[32])
{
    s->t += s->n;
    memset(s->buf + s->n, 0, 64 - s->n);
    blake2s_compress(s, 1);
    for (int i = 0; i < 8; i++)
        put_le32(out + 4 * i, s->h[i]);
}

/* ---- ChaCha20 (RFC 8439), one 64-byte block ---- */

void chacha20_block(const uint32_t key[8], uint64_t counter, const uint32_t nonce[2], uint8_t out[64])
{
    uint32_t x[16], st[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };
    for (int i = 0; i < 8; i++)
        st[4 + i] = key[i];
    st[12] = (uint32_t)counter;
    st[13] = (uint32_t)(counter >> 32);
    st[14] = nonce[0];
    st[15] = nonce[1];
    memcpy(x, st, sizeof x);
    static const uint8_t q[8][4] = {
        { 0, 4, 8, 12 }, { 1, 5, 9, 13 }, { 2, 6, 10, 14 }, { 3, 7, 11, 15 },
        { 0, 5, 10, 15 }, { 1, 6, 11, 12 }, { 2, 7, 8, 13 }, { 3, 4, 9, 14 },
    };
    for (int r = 0; r < 10; r++)
        for (int i = 0; i < 8; i++) {
            int a = q[i][0], b = q[i][1], c = q[i][2], d = q[i][3];
            x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 16);
            x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 12);
            x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 8);
            x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 7);
        }
    for (int i = 0; i < 16; i++)
        put_le32(out + 4 * i, x[i] + st[i]);
}

/* ---- the pool and the generator ---- */

static struct blake2s pool;
static uint64_t pool_inputs;            /* how much has gone in since the last reseed */
static uint32_t crng_key[8];
static uint64_t crng_seeded_at;         /* ticks */
static int crng_reseeds;

/* interrupts: a small pool mixed cheaply, folded into the big one now and
   then (Linux's fast_mix) */
static uint32_t fast[4];
static int fast_count;

static void mix(const void *data, size_t n)
{
    blake2s_update(&pool, data, n);
    pool_inputs += n;
}

int arch_random_word(uint64_t *v);      /* the CPU's RDSEED/RDRAND, if any */

/* n words of the CPU's randomness into the pool (as much as it gives) */
static void mix_cpu(int n)
{
    for (int i = 0; i < n; i++) {
        uint64_t v;
        if (!arch_random_word(&v))
            return;
        blake2s_update(&pool, &v, sizeof v);
        pool_inputs += sizeof v;
    }
}

/* BLAKE2s(d || tag) */
static void derive(const uint8_t d[32], uint8_t tag, uint8_t out[32])
{
    struct blake2s s;
    blake2s_init(&s);
    blake2s_update(&s, d, 32);
    blake2s_update(&s, &tag, 1);
    blake2s_final(&s, out);
}

/* the pool's digest (with the old key, so nothing is lost) makes two
   things that cannot be worked back to it or to each other: the new key,
   and the seed the pool goes on from */
static void reseed(void)
{
    mix_cpu(4);
    struct blake2s s = pool;
    blake2s_update(&s, crng_key, sizeof crng_key);
    uint64_t c = cycles();
    blake2s_update(&s, &c, sizeof c);
    uint8_t d[32], k[32];
    blake2s_final(&s, d);
    derive(d, 1, k);
    for (int i = 0; i < 8; i++)
        crng_key[i] = le32(k + 4 * i);
    derive(d, 2, k);
    blake2s_init(&pool);
    blake2s_update(&pool, k, sizeof k);
    memset(d, 0, sizeof d);
    memset(k, 0, sizeof k);
    memset(&s, 0, sizeof s);
    pool_inputs = 0;
    crng_seeded_at = ticks;
    crng_reseeds++;
}

void random_add(const void *data, size_t n)
{
    mix(data, n);
}

void random_add_interrupt(int irq)
{
    uint64_t c = cycles();
    fast[0] += (uint32_t)c;
    fast[1] ^= (uint32_t)(c >> 32) ^ (uint32_t)irq;
    fast[2] += (uint32_t)ticks;
    /* two rounds of the ARX mix Linux uses for this */
    for (int i = 0; i < 2; i++) {
        fast[0] += fast[1]; fast[1] = rotl32(fast[1], 6);  fast[1] ^= fast[0];
        fast[2] += fast[3]; fast[3] = rotl32(fast[3], 27); fast[3] ^= fast[2];
        fast[0] += fast[3]; fast[3] = rotl32(fast[3], 16); fast[3] ^= fast[0];
        fast[2] += fast[1]; fast[1] = rotl32(fast[1], 11); fast[1] ^= fast[2];
    }
    if (++fast_count >= 64) {
        mix(fast, sizeof fast);
        fast_count = 0;
    }
}

/* at boot: the CPU's random source (RDSEED, RDRAND) if it has one, the
   cycle counter's jitter around work whose timing varies (memory, the
   timer), and the wall clock */
void random_init(void)
{
    blake2s_init(&pool);
    static uint8_t scratch[4096];
    uint64_t prev = cycles();
    for (int i = 0; i < 4096; i++) {
        scratch[(i * 167) & 4095] += (uint8_t)prev;
        uint64_t now = cycles();
        uint32_t d = (uint32_t)(now - prev);
        mix(&d, sizeof d);
        prev = now;
    }
    int64_t sec, nsec;
    realtime_now(&sec, &nsec);
    mix(&sec, sizeof sec);
    mix(&nsec, sizeof nsec);
    mix(scratch, sizeof scratch);
    mix_cpu(32);
    reseed();
}

void random_bytes(void *buf, size_t n)
{
    /* a reseed after a minute; at first after every few seconds of
       interrupts, while the pool is young */
    uint64_t age = ticks - crng_seeded_at;
    if (pool_inputs >= 64 && (age >= 60 * HZ || (crng_reseeds < 8 && age >= (uint64_t)crng_reseeds * HZ)))
        reseed();
    static const uint32_t nonce[2];
    uint8_t block[64];
    uint8_t *out = buf;
    uint64_t counter = 0;
    /* the first block's first half is the next key */
    chacha20_block(crng_key, counter++, nonce, block);
    for (int i = 0; i < 8; i++)
        crng_key[i] = le32(block + 4 * i);
    size_t k = n < 32 ? n : 32;
    memcpy(out, block + 32, k);
    out += k;
    n -= k;
    /* the rest from the new key, then the key once more replaced */
    while (n) {
        chacha20_block(crng_key, counter++, nonce, block);
        k = n < 64 ? n : 64;
        memcpy(out, block, k);
        out += k;
        n -= k;
    }
    if (counter > 1) {
        chacha20_block(crng_key, counter, nonce, block);
        for (int i = 0; i < 8; i++)
            crng_key[i] = le32(block + 4 * i);
    }
    memset(block, 0, sizeof block);
}

uint64_t random_u64(void)
{
    uint64_t v;
    random_bytes(&v, sizeof v);
    return v;
}

/* /dev/random's and /dev/urandom's requests (linux/random.h). The pool is
   not counted in bits: 256 are always there, and "credited" means the key is
   made anew from it at once (seedrng, systemd: the last boot's seed). */
long random_ioctl(uint64_t req, unsigned long arg)
{
    int32_t head[2];                    /* bits it is worth, bytes that follow */
    switch ((uint32_t)req) {
    case 0x80045200:                    /* RNDGETENTCNT */
        head[0] = 256;
        return put_user(head[0], arg);
    case 0x40045201:                    /* RNDADDTOENTCNT */
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (get_user(head[0], arg))
            return -EFAULT;
        return head[0] < 0 ? -EINVAL : 0;
    case 0x40085203: {                  /* RNDADDENTROPY */
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (copy_from_user(head, arg, sizeof head))
            return -EFAULT;
        if (head[0] < 0 || head[1] < 0)
            return -EINVAL;
        uint8_t part[64];
        uint32_t n = (uint32_t)head[1] < 65536 ? (uint32_t)head[1] : 65536;
        long r = 0;
        arg += sizeof head;
        for (uint32_t k; n && !r; n -= k, arg += k) {
            k = n < sizeof part ? n : sizeof part;
            if (copy_from_user(part, arg, k))
                r = -EFAULT;
            else
                mix(part, k);
        }
        memset(part, 0, sizeof part);
        if (!r && head[0] > 0)
            reseed();
        return r;
    }
    case 0x5204:                        /* RNDZAPENTCNT, RNDCLEARPOOL: nothing is counted */
    case 0x5206:
        return capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
    case 0x5207:                        /* RNDRESEEDCRNG */
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        reseed();
        return 0;
    }
    return -ENOTTY;
}
