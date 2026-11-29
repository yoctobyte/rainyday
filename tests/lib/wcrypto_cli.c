/* Rainyday: kernel/lib/wcrypto.c on the host, for tools/wcryptotest.py:
   a line per call, "op hex hex ...", its answer as hex ("-" for a
   refusal). The ops: sha1 sha256 (one argument), hmac1 hmac256 (key,
   data), pbkdf2 (pass, ssid, iterations, length), cbce cbcd (key, iv,
   data), cmac (key, data), unwrap (kek, cipher), ccme (key, nonce, M, plain, aad: crypt then
   tag), ccmd (key, nonce, M, crypt, aad, tag), gmac (key, iv, aad), seal
   (tk, frame, hdrlen, pn, keyid), open (tk, hdr, data). Numbers as
   decimal. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../kernel/lib/wcrypto.h"

static uint8_t arg[8][4096];
static size_t alen[8];

static int unhex(const char *s, uint8_t *o, size_t *n)
{
    size_t l = strlen(s);
    if (l == 1 && s[0] == '.') {        /* (an empty argument) */
        *n = 0;
        return 0;
    }
    if (l % 2 || l / 2 > 4096)
        return -1;
    for (size_t i = 0; i < l / 2; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1)
            return -1;
        o[i] = (uint8_t)v;
    }
    *n = l / 2;
    return 0;
}

static void out(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
    printf("\n");
}

int main(void)
{
    char line[20000], op[16];
    static uint8_t r[8192];
    while (fgets(line, sizeof line, stdin)) {
        char *tok = strtok(line, " \n");
        if (!tok)
            continue;
        snprintf(op, sizeof op, "%s", tok);
        int na = 0;
        char *raw[8];
        while (na < 8 && (tok = strtok(0, " \n"))) {
            raw[na] = tok;
            if (unhex(tok, arg[na], &alen[na]) < 0)
                alen[na] = 0;
            na++;
        }
        const uint8_t *v[1] = { arg[1] };
        size_t vl[1] = { alen[1] };
        if (!strcmp(op, "sha1")) {
            struct sha1 s;
            sha1_init(&s);
            sha1_update(&s, arg[0], alen[0] / 2);  /* (in two pieces) */
            sha1_update(&s, arg[0] + alen[0] / 2, alen[0] - alen[0] / 2);
            sha1_final(&s, r);
            out(r, 20);
        } else if (!strcmp(op, "sha256")) {
            const uint8_t *a2[2] = { arg[0], arg[0] + alen[0] / 3 };
            size_t l2[2] = { alen[0] / 3, alen[0] - alen[0] / 3 };
            sha256_vector(2, a2, l2, r);
            out(r, 32);
        } else if (!strcmp(op, "hmac1")) {
            hmac_sha1_vector(arg[0], alen[0], 1, v, vl, r);
            out(r, 20);
        } else if (!strcmp(op, "hmac256")) {
            hmac_sha256_vector(arg[0], alen[0], 1, v, vl, r);
            out(r, 32);
        } else if (!strcmp(op, "pbkdf2")) {
            char pass[4097];
            memcpy(pass, arg[0], alen[0]);
            pass[alen[0]] = 0;
            size_t n = (size_t)atoi(raw[3]);
            pbkdf2_sha1(pass, arg[1], alen[1], atoi(raw[2]), r, n);
            out(r, n);
        } else if (!strcmp(op, "cbce") || !strcmp(op, "cbcd")) {
            int e = op[3] == 'e' ? aes128_cbc_encrypt(arg[0], arg[1], arg[2], alen[2])
                                 : aes128_cbc_decrypt(arg[0], arg[1], arg[2], alen[2]);
            if (e < 0)
                printf("-\n");
            else
                out(arg[2], alen[2]);
        } else if (!strcmp(op, "unwrap")) {
            if (alen[1] < 16 || alen[1] % 8 || aes128_unwrap(arg[0], alen[1] / 8 - 1, arg[1], r) < 0)
                printf("-\n");
            else
                out(r, alen[1] - 8);
        } else if (!strcmp(op, "cmac")) {
            aes128_cmac(arg[0], arg[1], alen[1], r);
            out(r, 16);
        } else if (!strcmp(op, "ccme")) {
            size_t M = (size_t)atoi(raw[2]);
            if (aes128_ccm_encrypt(arg[0], arg[1], M, arg[3], alen[3], arg[4], alen[4], r, r + alen[3]) < 0)
                printf("-\n");
            else
                out(r, alen[3] + M);
        } else if (!strcmp(op, "ccmd")) {
            size_t M = (size_t)atoi(raw[2]);
            if (aes128_ccm_decrypt(arg[0], arg[1], M, arg[3], alen[3], arg[4], alen[4], arg[5], r) < 0)
                printf("-\n");
            else
                out(r, alen[3]);
        } else if (!strcmp(op, "gmac")) {
            aes128_gmac(arg[0], arg[1], alen[1], arg[2], alen[2], r);
            out(r, 16);
        } else if (!strcmp(op, "seal")) {
            size_t hl = (size_t)atoi(raw[2]);
            size_t n = ccmp_seal(arg[0], arg[1], alen[1] - 8, hl, arg[3], atoi(raw[4]), r);
            if (!n)
                printf("-\n");
            else
                out(r, n);
        } else if (!strcmp(op, "open")) {
            long n = ccmp_open(arg[0], arg[1], arg[2], alen[2], 0, r);
            if (n < 0)
                printf("-\n");
            else
                out(r, (size_t)n);
        } else {
            printf("? %s\n", op);
        }
        fflush(stdout);
    }
    return 0;
}
