/* Rainyday: the crypto Wi-Fi's WPA needs (lib/wcrypto.c): SHA-1, SHA-256,
   their HMACs, PBKDF2-SHA1 (a passphrase's PSK), AES-128 (a block, CBC,
   CMAC/OMAC1, CCM, GMAC) and CCMP's framing of an 802.11 frame. Plain C,
   no allocation: the callers give the buffers. Checked against Python's
   cryptography and hashlib by tools/wcryptotest.sh. */
#ifndef RAINYDAY_WCRYPTO_H
#define RAINYDAY_WCRYPTO_H
#include <stdint.h>
#include <stddef.h>

struct sha1 { uint32_t h[5]; uint64_t n; uint8_t buf[64]; };
struct sha256 { uint32_t h[8]; uint64_t n; uint8_t buf[64]; };
void sha1_init(struct sha1 *s);
void sha1_update(struct sha1 *s, const void *p, size_t n);
void sha1_final(struct sha1 *s, uint8_t out[20]);
void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *p, size_t n);
void sha256_final(struct sha256 *s, uint8_t out[32]);

/* the vector forms wpa_supplicant's calls take: n pieces, hashed as one */
void sha256_vector(size_t n, const uint8_t *addr[], const size_t *len, uint8_t out[32]);
void hmac_sha1_vector(const uint8_t *key, size_t key_len, size_t n, const uint8_t *addr[], const size_t *len,
                      uint8_t mac[20]);
void hmac_sha256_vector(const uint8_t *key, size_t key_len, size_t n, const uint8_t *addr[], const size_t *len,
                        uint8_t mac[32]);
/* IEEE 802.11's PSK: PBKDF2-HMAC-SHA1(passphrase, ssid, iterations), buflen bytes */
void pbkdf2_sha1(const char *pass, const uint8_t *ssid, size_t ssid_len, int iterations, uint8_t *buf, size_t buflen);

struct aes128 { uint8_t rk[176]; };
void aes128_init(struct aes128 *a, const uint8_t key[16]);
void aes128_encrypt(const struct aes128 *a, const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt(const struct aes128 *a, const uint8_t in[16], uint8_t out[16]);
/* in place; len a multiple of 16 (else -1) */
int aes128_cbc_encrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t *data, size_t len);
int aes128_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], uint8_t *data, size_t len);
/* RFC 3394 key unwrap: cipher (8 * (n + 1) bytes) into plain (8 * n);
   -1 when its check value is wrong (plain then zeroed) */
int aes128_unwrap(const uint8_t kek[16], size_t n, const uint8_t *cipher, uint8_t *plain);
/* CMAC (OMAC1) */
void aes128_cmac(const uint8_t key[16], const uint8_t *data, size_t len, uint8_t mac[16]);
/* CCM with a 13-byte nonce (L = 2), an M-byte tag (4..16, even):
   encrypt into crypt[len] and auth[M]; decrypt -1 when the tag is wrong
   (plain then zeroed) */
int aes128_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13], size_t M, const uint8_t *plain, size_t len,
                       const uint8_t *aad, size_t aad_len, uint8_t *crypt, uint8_t *auth);
int aes128_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13], size_t M, const uint8_t *crypt, size_t len,
                       const uint8_t *aad, size_t aad_len, const uint8_t *auth, uint8_t *plain);
/* GMAC: GCM's tag over aad alone */
void aes128_gmac(const uint8_t key[16], const uint8_t *iv, size_t iv_len, const uint8_t *aad, size_t aad_len,
                 uint8_t tag[16]);

/* CCMP (IEEE 802.11, as wpa_supplicant's ccmp.c and ESP-IDF's callbacks):
   seal: frame holds the header (hdrlen), 8 bytes for the CCMP header, then
   len - hdrlen bytes of payload; out (hdrlen + 16 + len - hdrlen bytes)
   gets the header (Protected set), the CCMP header from pn[6] (PN5
   first) and keyid, the payload encrypted and the 8-byte MIC; its length
   returned (0: a header too short).
   open: data is the CCMP header, the payload and the MIC (data_len), hdr
   the frame's 802.11 header; the payload into out (data_len - 16 bytes):
   that length, or -1 (too short, or the MIC wrong). espnow: ESP-NOW's
   variant (no MIC, priority 0). */
size_t ccmp_seal(const uint8_t tk[16], const uint8_t *frame, size_t len, size_t hdrlen, const uint8_t pn[6],
                 int keyid, uint8_t *out);
long ccmp_open(const uint8_t tk[16], const uint8_t *hdr, const uint8_t *data, size_t data_len, int espnow,
               uint8_t *out);

#endif
