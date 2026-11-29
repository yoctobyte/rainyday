/* Rainyday: a WPA2-PSK station's side of IEEE 802.11's handshakes
   (lib/wpa.c): CCMP for both the pairwise and the group cipher, nothing
   else (no TKIP, no WPA1, no PMF, no SAE). The 4-way handshake and the
   group key handshake on EAPOL-Key frames, as pure functions over a
   state the caller keeps: what to send back and which keys to install
   come out, the radio's work stays with the caller. Checked against an
   authenticator written apart (tools/wpatest.py, tools/wcryptotest.sh). */
#ifndef RAINYDAY_WPA_H
#define RAINYDAY_WPA_H
#include <stdint.h>
#include <stddef.h>

#define WPA_RSN_IE_LEN  22              /* ours: 0x30, 20, version 1, CCMP, 1 CCMP, 1 PSK, capabilities 0 */

struct wpa_sta {
    uint8_t pmk[32];
    uint8_t aa[6], spa[6];              /* the AP's address, ours */
    uint8_t anonce[32], snonce[32];
    uint8_t kck[16], kek[16], tk[16];   /* the PTK, from message 1 on */
    uint64_t replay;                    /* the last replay counter taken */
    int have_replay;
    int state;                          /* WPA_IDLE .. WPA_DONE */
    /* what message 3 or the group handshake gave: installed by the caller
       once its answer is sent */
    uint8_t gtk[32];
    size_t gtk_len;
    int gtk_idx, gtk_tx;
    uint8_t gtk_rsc[6];
};

enum { WPA_IDLE, WPA_STARTED, WPA_PTK_TAKEN, WPA_DONE };

/* what wpa_rx asks of the caller (bits), or a negative error */
#define WPA_SEND        1               /* send reply[0..*reply_len) to the AP (an EAPOL frame, 802.1X header on) */
#define WPA_INSTALL_PTK 2               /* once sent: tk as the pairwise key */
#define WPA_INSTALL_GTK 4               /* once sent: gtk[gtk_len] at gtk_idx, gtk_rsc */
#define WPA_COMPLETE    8               /* the 4-way handshake done (message 4 out) */

/* a new association: the addresses, the PMK (a passphrase's, wpa_psk) */
void wpa_start(struct wpa_sta *s, const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6]);
/* IEEE 802.11's PSK from a passphrase (8..63 characters) or 64 hex digits;
   -1 for neither */
int wpa_psk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);
/* our RSN element (WPA_RSN_IE_LEN bytes): the association request's */
void wpa_rsn_ie(uint8_t ie[WPA_RSN_IE_LEN]);

/* an EAPOL frame from the AP (from its 802.1X header). nonce: 32 fresh
   random bytes (used only for a message 1). reply: room for 256 bytes.
   Returns WPA_* bits, 0 (nothing to do: not ours, or ignored), or -1 (a
   frame to refuse: bad MIC, a replay, an ANonce changed in message 3, a
   cipher not CCMP) */
int wpa_rx(struct wpa_sta *s, const uint8_t *frame, size_t len, const uint8_t nonce[32], uint8_t *reply,
           size_t *reply_len);

/* an RSN element (0x30 ...) as the Wi-Fi libraries want it told
   (wifi_wpa_ie_t's fields: WPA_PROTO_*, cipher bits as WPA_CIPHER_*,
   WPA_KEY_MGMT_* bits, the capabilities); -1 when malformed */
struct wpa_ie_info { int proto, pairwise, group, key_mgmt, capabilities, mgmt_group; };
int wpa_parse_rsn(const uint8_t *ie, size_t len, struct wpa_ie_info *out);

#define WPA_PROTO_RSN       2           /* (BIT(1); WPA1's BIT(0)) */
#define WPA_CIPHER_NONE     (1 << 0)
#define WPA_CIPHER_TKIP     (1 << 1)
#define WPA_CIPHER_CCMP     (1 << 3)
#define WPA_CIPHER_WEP40    (1 << 7)
#define WPA_CIPHER_WEP104   (1 << 8)
#define WPA_CIPHER_AES_128_CMAC (1 << 5)
#define WPA_CIPHER_SMS4     (1 << 10)
#define WPA_CIPHER_GCMP     (1 << 11)   /* (ESP-IDF's numbering, its defs.h: not upstream's) */
#define WPA_CIPHER_GCMP_256 (1 << 12)
#define WPA_CIPHER_BIP_GMAC_128 (1 << 13)
#define WPA_CIPHER_BIP_GMAC_256 (1 << 14)
#define WPA_KEY_MGMT_IEEE8021X  (1 << 0)
#define WPA_KEY_MGMT_PSK        (1 << 1)
#define WPA_KEY_MGMT_FT_IEEE8021X (1 << 5)
#define WPA_KEY_MGMT_FT_PSK     (1 << 6)
#define WPA_KEY_MGMT_IEEE8021X_SHA256 (1 << 7)
#define WPA_KEY_MGMT_PSK_SHA256 (1 << 8)
#define WPA_KEY_MGMT_SAE        (1 << 10)
#define WPA_KEY_MGMT_OWE        (1 << 22)

#endif
