/* Rainyday: a WPA2-PSK station's handshakes (lib/wpa.h), from IEEE
   802.11-2020 12.7: EAPOL-Key frames (12.7.2), the PTK by PRF-384 over
   HMAC-SHA1 (12.7.1.2/3), the MIC HMAC-SHA1-128 and the key data AES key
   wrap (key descriptor version 2), the 4-way handshake (12.7.6) and the
   group key handshake (12.7.7) as the supplicant sees them. */
#include "wpa.h"
#include "wcrypto.h"
#include "string.h"

/* an EAPOL-Key frame: the 802.1X header, then the descriptor */
#define X_VER       0
#define X_TYPE      1                   /* 3: EAPOL-Key */
#define X_LEN       2
#define K_DESC      4                   /* 2: RSN */
#define K_INFO      5
#define K_KEYLEN    7
#define K_REPLAY    9
#define K_NONCE     17
#define K_IV        49
#define K_RSC       65
#define K_ID        73
#define K_MIC       81
#define K_DATALEN   97
#define K_DATA      99

#define KI_VER_MASK 7
#define KI_VER_AES  2                   /* HMAC-SHA1-128 MIC, AES key wrap */
#define KI_PAIRWISE (1 << 3)
#define KI_INSTALL  (1 << 6)
#define KI_ACK      (1 << 7)
#define KI_MIC      (1 << 8)
#define KI_SECURE   (1 << 9)
#define KI_ERROR    (1 << 10)
#define KI_REQUEST  (1 << 11)
#define KI_ENCDATA  (1 << 12)

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put16(uint8_t *p, size_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint64_t get64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

static void wipe(void *p, size_t n)
{
    volatile uint8_t *q = p;
    while (n--)
        *q++ = 0;
}

static const uint8_t rsn_ie[WPA_RSN_IE_LEN] = {
    0x30, 20, 1, 0,
    0x00, 0x0f, 0xac, 4,                /* group: CCMP */
    1, 0, 0x00, 0x0f, 0xac, 4,          /* pairwise: CCMP */
    1, 0, 0x00, 0x0f, 0xac, 2,          /* AKM: PSK */
    0, 0,                               /* capabilities */
};

void wpa_rsn_ie(uint8_t ie[WPA_RSN_IE_LEN])
{
    memcpy(ie, rsn_ie, WPA_RSN_IE_LEN);
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int wpa_psk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32])
{
    size_t n = strlen(pass);
    if (n == 64) {                      /* the PSK itself */
        for (int i = 0; i < 32; i++) {
            int hi = hexval(pass[2 * i]), lo = hexval(pass[2 * i + 1]);
            if (hi < 0 || lo < 0)
                return -1;
            pmk[i] = (uint8_t)(hi << 4 | lo);
        }
        return 0;
    }
    if (n < 8 || n > 63 || ssid_len > 32)
        return -1;
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)pass[i] < 32 || (uint8_t)pass[i] > 126)
            return -1;                  /* (ASCII, printable: 802.11's rule) */
    pbkdf2_sha1(pass, ssid, ssid_len, 4096, pmk, 32);
    return 0;
}

void wpa_start(struct wpa_sta *s, const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6])
{
    wipe(s, sizeof *s);
    memcpy(s->pmk, pmk, 32);
    memcpy(s->aa, aa, 6);
    memcpy(s->spa, spa, 6);
    s->state = WPA_STARTED;
}

/* PRF-384 (IEEE 802.11 12.7.1.2): the PTK */
static void derive_ptk(struct wpa_sta *s)
{
    static const char label[] = "Pairwise key expansion";
    uint8_t data[76], out[60], zero = 0, i;
    int a_first = memcmp(s->aa, s->spa, 6) < 0, an_first = memcmp(s->anonce, s->snonce, 32) < 0;
    memcpy(data, a_first ? s->aa : s->spa, 6);
    memcpy(data + 6, a_first ? s->spa : s->aa, 6);
    memcpy(data + 12, an_first ? s->anonce : s->snonce, 32);
    memcpy(data + 44, an_first ? s->snonce : s->anonce, 32);
    for (i = 0; i < 3; i++) {
        const uint8_t *addr[4] = { (const uint8_t *)label, &zero, data, &i };
        size_t len[4] = { sizeof label - 1, 1, sizeof data, 1 };
        hmac_sha1_vector(s->pmk, 32, 4, addr, len, out + 20 * i);
    }
    memcpy(s->kck, out, 16);
    memcpy(s->kek, out + 16, 16);
    memcpy(s->tk, out + 32, 16);
    wipe(out, sizeof out);
}

static void mic(const uint8_t kck[16], const uint8_t *frame, size_t len, uint8_t out[16])
{
    uint8_t m[20];
    const uint8_t *addr[1] = { frame };
    size_t l[1] = { len };
    hmac_sha1_vector(kck, 16, 1, addr, l, m);
    memcpy(out, m, 16);
}

/* a frame's MIC as it should be (computed with its own MIC field zeroed) */
static int mic_ok(const uint8_t kck[16], const uint8_t *frame, size_t len)
{
    uint8_t copy[512], m[16], diff = 0;
    if (len > sizeof copy)
        return 0;
    memcpy(copy, frame, len);
    memset(copy + K_MIC, 0, 16);
    mic(kck, copy, len, m);
    for (int i = 0; i < 16; i++)
        diff |= (uint8_t)(m[i] ^ frame[K_MIC + i]);
    return !diff;
}

/* our EAPOL-Key frame: info, the replay counter echoed, a nonce or none,
   key data, the MIC filled in when kck */
static size_t build(uint8_t *out, uint16_t info, const uint8_t replay[8], const uint8_t *nonce, const uint8_t *data,
                    size_t dlen, const uint8_t *kck)
{
    size_t n = K_DATA + dlen;
    memset(out, 0, K_DATA);
    out[X_VER] = 1;                     /* (802.1X-2001: what APs take from any station) */
    out[X_TYPE] = 3;
    put16(out + X_LEN, n - 4);
    out[K_DESC] = 2;
    put16(out + K_INFO, info);
    memcpy(out + K_REPLAY, replay, 8);
    if (nonce)
        memcpy(out + K_NONCE, nonce, 32);
    put16(out + K_DATALEN, dlen);
    if (dlen)
        memcpy(out + K_DATA, data, dlen);
    if (kck)
        mic(kck, out, n, out + K_MIC);
    return n;
}

/* the GTK KDE in decrypted key data (0xdd, len, 00-0f-ac, 1, keyid|tx, 0, GTK) */
static int find_gtk(struct wpa_sta *s, const uint8_t *d, size_t n)
{
    for (size_t at = 0; at + 2 <= n;) {
        uint8_t id = d[at], l = d[at + 1];
        if (id == 0xdd && l == 0)
            break;                      /* (the padding) */
        if (at + 2 + l > n)
            return -1;
        if (id == 0xdd && l >= 6 && d[at + 2] == 0x00 && d[at + 3] == 0x0f && d[at + 4] == 0xac && d[at + 5] == 1) {
            size_t gl = (size_t)l - 6;
            if (gl != 16)
                return -1;              /* (CCMP's GTK: 16 bytes) */
            s->gtk_idx = d[at + 6] & 3;
            s->gtk_tx = d[at + 6] >> 2 & 1;
            memcpy(s->gtk, d + at + 8, gl);
            s->gtk_len = gl;
            return s->gtk_idx == 0 ? -1 : 0;    /* (key 0 is the pairwise one's) */
        }
        at += 2 + (size_t)l;
    }
    return -1;
}

/* message 3's or the group message's key data: unwrapped, its GTK; for
   message 3 its RSN element must name CCMP as the pairwise cipher */
static int key_data(struct wpa_sta *s, const uint8_t *frame, size_t dlen, int pairwise)
{
    uint8_t plain[256];
    if (dlen < 24 || dlen % 8 || dlen - 8 > sizeof plain)
        return -1;
    if (aes128_unwrap(s->kek, dlen / 8 - 1, frame + K_DATA, plain) < 0)
        return -1;
    size_t n = dlen - 8;
    int r = find_gtk(s, plain, n);
    if (r == 0 && pairwise) {
        r = -1;
        for (size_t at = 0; at + 2 <= n; at += 2 + (size_t)plain[at + 1])
            if (plain[at] == 0x30) {
                struct wpa_ie_info info;
                if (at + 2 + plain[at + 1] <= n && wpa_parse_rsn(plain + at, 2 + (size_t)plain[at + 1], &info) == 0 &&
                    (info.pairwise & WPA_CIPHER_CCMP) && info.group == WPA_CIPHER_CCMP &&
                    (info.key_mgmt & WPA_KEY_MGMT_PSK))
                    r = 0;
                break;
            }
    }
    wipe(plain, sizeof plain);
    return r;
}

static void rsc(struct wpa_sta *s, const uint8_t *frame)
{
    memcpy(s->gtk_rsc, frame + K_RSC, 6);  /* (the PN's 6 bytes, as the frame gives them: low first) */
}

int wpa_rx(struct wpa_sta *s, const uint8_t *frame, size_t len, const uint8_t nonce[32], uint8_t *reply,
           size_t *reply_len)
{
    if (s->state == WPA_IDLE || len < K_DATA || frame[X_TYPE] != 3 || frame[K_DESC] != 2)
        return 0;                       /* (not an RSN EAPOL-Key frame, or no association) */
    size_t blen = (size_t)get16(frame + X_LEN) + 4, dlen = get16(frame + K_DATALEN);
    if (blen > len || blen < K_DATA + dlen)
        return -1;
    len = blen;                         /* (what is past the 802.1X body: padding) */
    uint16_t info = get16(frame + K_INFO);
    if ((info & KI_VER_MASK) != KI_VER_AES || !(info & KI_ACK) || (info & (KI_REQUEST | KI_ERROR)))
        return -1;
    uint64_t replay = get64(frame + K_REPLAY);
    if (s->have_replay && replay <= s->replay && (info & KI_MIC))
        return -1;                      /* (a replay; message 1, unprotected, may come again) */
    if (info & KI_PAIRWISE) {
        if (!(info & KI_MIC)) {         /* message 1: the ANonce */
            if (s->state == WPA_DONE)
                s->state = WPA_STARTED; /* (a new handshake: the AP rekeys the PTK) */
            if (s->state == WPA_STARTED || memcmp(s->anonce, frame + K_NONCE, 32) != 0) {
                memcpy(s->anonce, frame + K_NONCE, 32);
                memcpy(s->snonce, nonce, 32);
                derive_ptk(s);
            }
            s->state = WPA_PTK_TAKEN;
            *reply_len = build(reply, KI_VER_AES | KI_PAIRWISE | KI_MIC, frame + K_REPLAY, s->snonce, rsn_ie,
                               WPA_RSN_IE_LEN, s->kck);
            return WPA_SEND;            /* (the replay counter is not taken from an unprotected frame) */
        }
        /* message 3: install, MIC, secure, encrypted key data with the GTK */
        if (s->state != WPA_PTK_TAKEN || !(info & KI_INSTALL) || !(info & KI_SECURE) || !(info & KI_ENCDATA) ||
            memcmp(s->anonce, frame + K_NONCE, 32) != 0 || !mic_ok(s->kck, frame, len))
            return -1;
        if (key_data(s, frame, dlen, 1) < 0)
            return -1;
        rsc(s, frame);
        s->replay = replay;
        s->have_replay = 1;
        s->state = WPA_DONE;
        *reply_len = build(reply, KI_VER_AES | KI_PAIRWISE | KI_MIC | KI_SECURE, frame + K_REPLAY, 0, 0, 0, s->kck);
        return WPA_SEND | WPA_INSTALL_PTK | WPA_INSTALL_GTK | WPA_COMPLETE;
    }
    /* the group key handshake's message 1: a new GTK */
    if (s->state != WPA_DONE || !(info & KI_MIC) || !(info & KI_SECURE) || !(info & KI_ENCDATA) ||
        !mic_ok(s->kck, frame, len))
        return -1;
    if (key_data(s, frame, dlen, 0) < 0)
        return -1;
    rsc(s, frame);
    s->replay = replay;
    s->have_replay = 1;
    *reply_len = build(reply, KI_VER_AES | KI_MIC | KI_SECURE, frame + K_REPLAY, 0, 0, 0, s->kck);
    return WPA_SEND | WPA_INSTALL_GTK;
}

/* ---- an AP's RSN element ---- */
static int cipher_bit(const uint8_t *sel)
{
    if (sel[0] != 0x00 || sel[1] != 0x0f || sel[2] != 0xac)
        return 0;
    switch (sel[3]) {
    case 0: return WPA_CIPHER_NONE;     /* (use the group cipher) */
    case 1: return WPA_CIPHER_WEP40;
    case 2: return WPA_CIPHER_TKIP;
    case 4: return WPA_CIPHER_CCMP;
    case 5: return WPA_CIPHER_WEP104;
    case 6: return WPA_CIPHER_AES_128_CMAC;
    case 8: return WPA_CIPHER_GCMP;
    case 9: return WPA_CIPHER_GCMP_256;
    case 11: return WPA_CIPHER_BIP_GMAC_128;
    case 12: return WPA_CIPHER_BIP_GMAC_256;
    }
    return 0;
}

static int akm_bit(const uint8_t *sel)
{
    if (sel[0] != 0x00 || sel[1] != 0x0f || sel[2] != 0xac)
        return 0;
    switch (sel[3]) {
    case 1: return WPA_KEY_MGMT_IEEE8021X;
    case 2: return WPA_KEY_MGMT_PSK;
    case 3: return WPA_KEY_MGMT_FT_IEEE8021X;
    case 4: return WPA_KEY_MGMT_FT_PSK;
    case 5: return WPA_KEY_MGMT_IEEE8021X_SHA256;
    case 6: return WPA_KEY_MGMT_PSK_SHA256;
    case 8: return WPA_KEY_MGMT_SAE;
    case 18: return WPA_KEY_MGMT_OWE;
    }
    return 0;
}

/* (fields left out at the end take the standard's defaults: CCMP, 802.1X) */
int wpa_parse_rsn(const uint8_t *ie, size_t len, struct wpa_ie_info *out)
{
    memset(out, 0, sizeof *out);
    out->proto = WPA_PROTO_RSN;
    out->group = WPA_CIPHER_CCMP;
    out->pairwise = WPA_CIPHER_CCMP;
    out->key_mgmt = WPA_KEY_MGMT_IEEE8021X;
    if (len < 4 || ie[0] != 0x30 || (size_t)ie[1] + 2 > len || ie[1] < 2 || get16(ie + 2) != 0x0100)
        return -1;                      /* (version 1, little-endian) */
    const uint8_t *p = ie + 4, *end = ie + 2 + ie[1];
    if (end - p >= 4) {
        out->group = cipher_bit(p);
        p += 4;
    } else if (end != p)
        return -1;
    if (end - p >= 2) {
        size_t n = (size_t)(p[0] | p[1] << 8);
        p += 2;
        if (n == 0 || (size_t)(end - p) < 4 * n)
            return -1;
        out->pairwise = 0;
        for (size_t i = 0; i < n; i++, p += 4)
            out->pairwise |= cipher_bit(p);
    } else if (end != p)
        return -1;
    if (end - p >= 2) {
        size_t n = (size_t)(p[0] | p[1] << 8);
        p += 2;
        if (n == 0 || (size_t)(end - p) < 4 * n)
            return -1;
        out->key_mgmt = 0;
        for (size_t i = 0; i < n; i++, p += 4)
            out->key_mgmt |= akm_bit(p);
    } else if (end != p)
        return -1;
    if (end - p >= 2) {
        out->capabilities = p[0] | p[1] << 8;
        p += 2;
    }
    if (end - p >= 2) {                 /* PMKIDs: skipped */
        size_t n = (size_t)(p[0] | p[1] << 8);
        p += 2;
        if ((size_t)(end - p) < 16 * n)
            return -1;
        p += 16 * n;
    }
    if (end - p >= 4)
        out->mgmt_group = cipher_bit(p);
    else if (out->capabilities & (1 << 7))
        out->mgmt_group = WPA_CIPHER_AES_128_CMAC;     /* (MFPC: BIP-CMAC-128 when not named) */
    return 0;
}
