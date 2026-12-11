/* NOT: the host's trusted root certificates (ticket 0102), for the registry to offer to crypt32. ReactOS's
   crypt32's Root store is HKLM\Software\Microsoft\SystemCertificates\Root\Certificates (with the user's), each a
   key named by the certificate's SHA-1 holding a "Blob" (a serialized certificate: property 0x20, its DER). The
   host's own store is the one trusted: its bundle of PEM certificates read at NOT's start,
     $NOT_CA_FILE, else the first of the usual places (Debian's, Fedora's, Alpine's, openSUSE's).
   Here the bundle is read and each certificate handed, with its SHA-1, to the registry (nt_reg.c: certs_load). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "not.h"

/* ---- SHA-1 (FIPS 180-4): the key names, as Windows names them ---- */

static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++)
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)
            f = (b & c) | (~b & d), k = 0x5A827999;
        else if (i < 40)
            f = b ^ c ^ d, k = 0x6ED9EBA1;
        else if (i < 60)
            f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
        else
            f = b ^ c ^ d, k = 0xCA62C1D6;
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rol(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void sha1(const uint8_t *p, size_t n, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    uint8_t last[128];
    size_t full = n / 64 * 64, rest = n - full;
    for (size_t i = 0; i < full; i += 64)
        sha1_block(h, p + i);
    memset(last, 0, sizeof last);
    memcpy(last, p + full, rest);
    last[rest] = 0x80;
    size_t ln = rest < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int i = 0; i < 8; i++)
        last[ln - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha1_block(h, last);
    if (ln == 128)
        sha1_block(h, last + 64);
    for (int i = 0; i < 20; i++)
        out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* ---- the bundle: PEM certificates ---- */

static int b64(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 :
           c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* a PEM body (base64, lines) to its bytes; its length, -1 if not base64 */
static long unbase64(const char *s, size_t n, uint8_t *out)
{
    uint32_t acc = 0;
    int bits = 0;
    long o = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i], v;
        if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t')
            continue;
        if ((v = b64(c)) < 0)
            return -1;
        acc = acc << 6 | (uint32_t)v;
        if ((bits += 6) >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    return o;
}

const char *certs_file(void)
{
    static const char *known[] = { "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                   "/etc/ssl/cert.pem", "/etc/ssl/ca-bundle.pem" };
    const char *e = getenv("NOT_CA_FILE");
    if (e && *e)
        return e;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        FILE *f = fopen(known[i], "r");
        if (f) {
            fclose(f);
            return known[i];
        }
    }
    return 0;
}

/* each certificate of the bundle to fn (its DER, its SHA-1); how many, -1: no bundle */
int certs_each(void (*fn)(const uint8_t *der, size_t n, const uint8_t sha[20], void *arg), void *arg)
{
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    const char *path = certs_file();
    FILE *f = path ? fopen(path, "r") : 0;
    if (!f)
        return -1;
    size_t cap = 1 << 20, len = 0;
    char *s = malloc(cap + 1);
    size_t r;
    while (s && (r = fread(s + len, 1, cap - len, f)) > 0)
        if ((len += r) == cap && !(s = realloc(s, (cap *= 2) + 1)))
            break;
    fclose(f);
    if (!s)
        return -1;
    s[len] = 0;
    int count = 0;
    for (char *p = s; (p = strstr(p, begin)); ) {
        char *b = p + sizeof begin - 1, *e = strstr(b, end);
        if (!e)
            break;
        uint8_t *der = malloc((size_t)(e - b));
        long n = der ? unbase64(b, (size_t)(e - b), der) : -1;
        if (n > 0) {
            uint8_t h[20];
            sha1(der, (size_t)n, h);
            fn(der, (size_t)n, h, arg);
            count++;
        }
        free(der);
        p = e + sizeof end - 1;
    }
    free(s);
    return count;
}
