/* Rainyday Xtensa (ESP32-S3): Wi-Fi with Espressif's libraries (ticket
   0068), built when WIFI_BLOBS= names the directory
   tools/esp32-wifi-blobs.sh fills (the libraries, rom-wifi.ld). What
   ESP-IDF's open esp_wifi_init does that a scan needs, its init config
   (ESP-IDF v6.0.1's wifi_init_config_t, 152 bytes, with its S3 defaults
   read from its own macro), and what the libraries call outside the OS
   table. ktest=wifi: start the radio, scan, list what answers.
   wifi.ssid=NAME: a station on that network, open or (wifi.psk=, a
   passphrase of 8..63 characters or 64 hex digits) WPA2-PSK with CCMP:
   our own supplicant, lib/wpa.c, behind the libraries' wpa_funcs; the
   interface wlan0: its frames from
   the libraries' rx callback into net_rx, out through esp_wifi_internal_tx
   (from a thread of its own: a frame can be sent from any context, the
   tick's too, and the libraries' call may wait), its carrier on while
   associated, a connect again a few seconds after each disconnect. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "asm/cpu.h"
#include "../../proc.h"
#include "../../rtos.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../net/net.h"
#include "../../random.h"
#include "../../lib/wcrypto.h"
#include "../../lib/wpa.h"
#include "wifi_osi.h"

/* ---- the libraries' API (esp_wifi.h, esp_private/wifi.h) ---- */
int esp_wifi_init_internal(const void *config);
int esp_wifi_set_mode(int mode);
int esp_wifi_start(void);
int esp_wifi_scan_start(const void *config, _Bool block);
int esp_wifi_scan_get_ap_num(uint16_t *n);
int esp_wifi_scan_get_ap_records(uint16_t *n, void *records);
int esp_wifi_set_config(int ifx, void *conf);
int esp_wifi_connect_internal(void);
int esp_wifi_internal_reg_rxcb(int ifx, int (*fn)(void *buffer, uint16_t len, void *eb));
int esp_wifi_internal_tx(int ifx, void *buffer, uint16_t len);
void esp_wifi_internal_free_rx_buffer(void *eb);
/* the supplicant's side (esp_supplicant/src/esp_wifi_driver.h) */
struct wifi_ssid { int len; uint8_t ssid[32]; };
int esp_wifi_register_wpa_cb_internal(void *cb);
int esp_wifi_register_eapol_txdonecb_internal(void (*fn)(uint8_t *payload, size_t len, _Bool failed));
int esp_wifi_set_appie_internal(uint8_t type, uint8_t *ie, uint16_t len, uint8_t flag);
int esp_wifi_set_sta_key_internal(int alg, uint8_t *addr, int key_idx, int set_tx, uint8_t *seq, size_t seq_len,
                                  uint8_t *key, size_t key_len, int key_flag);
_Bool esp_wifi_auth_done_internal(void);
void esp_wifi_deauthenticate_internal(uint8_t reason);
uint8_t esp_wifi_sta_get_pairwise_cipher_internal(void);
uint8_t esp_wifi_sta_get_group_cipher_internal(void);
_Bool esp_wifi_sta_prof_is_rsn_internal(void);
int esp_wifi_get_macaddr_internal(uint8_t if_index, uint8_t *mac);

/* wifi_init_config_t: offsets as ESP-IDF's (checked with its header) */
struct wifi_init_config {
    void *osi_funcs;
    const void *crypto[11];             /* wpa_crypto_funcs_t: size, version, 9 calls (wpa_crypto below) */
    int32_t static_rx_buf_num, dynamic_rx_buf_num, tx_buf_type, static_tx_buf_num, dynamic_tx_buf_num;
    int32_t rx_mgmt_buf_type, rx_mgmt_buf_num, cache_tx_buf_num, csi_enable;
    int32_t ampdu_rx_enable, ampdu_tx_enable, amsdu_tx_enable, nvs_enable, nano_enable, rx_ba_win;
    int32_t wifi_task_core_id, beacon_max_len, mgmt_sbuf_num;
    uint64_t feature_caps;
    _Bool sta_disconnected_pm;
    int32_t espnow_max_encrypt_num, tx_hetb_queue_num;
    _Bool dump_hesigb_enable;
    int32_t magic;
};
typedef char check_size[sizeof(struct wifi_init_config) == 152 ? 1 : -1];
typedef char check_magic[offsetof(struct wifi_init_config, magic) == 144 ? 1 : -1];
typedef char check_caps[offsetof(struct wifi_init_config, feature_caps) == 120 ? 1 : -1];

/* wifi_ap_record_t: 92 bytes; what is read of it */
#define AP_SIZE   92
#define AP_SSID   6
#define AP_CHAN   39
#define AP_RSSI   44
#define AP_AUTH   48

/* ---- what the libraries call outside the table ---- */
const uint8_t g_espnow_user_oui[3] = { 0x18, 0xfe, 0x34 };  /* (ESPRESSIF_OUI: ESP-NOW's, unused) */

void free(void *p) { kfree(p); }
int puts(const char *s) { kprintf("%s\n", s); return 0; }

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, 1024, fmt, ap);   /* (the libraries format short lines) */
    va_end(ap);
    return n;
}

static int lib_printf(const char *fmt, va_list ap)
{
    if (wifi_log_level >= 3) {
        kprintf("wifi: ");
        kvprintf(fmt, ap);
    }
    return 0;
}

#define PRINTF_HOOK(name)                   \
    int name(const char *fmt, ...)          \
    {                                       \
        va_list ap;                         \
        va_start(ap, fmt);                  \
        lib_printf(fmt, ap);                \
        va_end(ap);                         \
        return 0;                           \
    }
PRINTF_HOOK(net80211_printf)
PRINTF_HOOK(pp_printf)
PRINTF_HOOK(phy_printf)
PRINTF_HOOK(coexist_printf)

/* wpa_supplicant's: hex digits to bytes; 0, or -1 for a non-hex digit */
static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int hexstr2bin(const char *hex, uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        int hi = hexval(hex[2 * i]), lo = hi < 0 ? -1 : hexval(hex[2 * i + 1]);
        if (lo < 0)
            return -1;
        buf[i] = (uint8_t)(hi << 4 | lo);
    }
    return 0;
}

/* ESP-MESH's (libmesh, not linked; mesh is never turned on): called only
   from the mesh paths, which a link without --gc-sections (pxx's) keeps */
void *g_mt;
#define MESH_NONE(name) int name(void); int name(void) { return 0; }
MESH_NONE(ieee80211_init_mesh_assoc_ie)
MESH_NONE(ieee80211_vnd_mesh_quick_get)
MESH_NONE(ieee80211_vnd_mesh_quick_set)
MESH_NONE(ieee80211_vnd_mesh_roots_get)
MESH_NONE(ieee80211_vnd_mesh_roots_set)
MESH_NONE(mesh_clear_parent_candidate)
MESH_NONE(mesh_get_parent_candidate)
MESH_NONE(mesh_get_parent_monitor_config)
MESH_NONE(mesh_get_rssi_threshold)
MESH_NONE(mesh_set_ie_crypto_config)
MESH_NONE(mesh_set_parent_candidate)
MESH_NONE(mesh_set_parent_monitor_config)
MESH_NONE(mesh_set_rssi_threshold)
MESH_NONE(mt_get_peer_info)
MESH_NONE(coex_pti_print)

/* libphy's own critical section: the interrupt mask, nested */
uint32_t phy_enter_critical(void) { return irq_save(); }
void phy_exit_critical(uint32_t ps) { irq_restore(ps); }

/* ---- the PHY (ESP-IDF's esp_phy for the S3: esp_phy_enable/disable,
   esp_phy_load_cal_and_init, the PLL tracking): libphy's start with its
   init data (wifi_phy_data.c) and a full calibration every boot (no NVS
   to keep one in), the digital registers kept across a disable, the PLL
   tracked each second ---- */
int register_chipv7_phy(const void *init_data, void *cal_data, int cal_mode);
char *get_phy_version_str(void);
void phy_init_param_set(uint8_t param);
void phy_bbpll_en_usb(_Bool en);
uint8_t phy_dig_reg_backup(_Bool backup, uint32_t *mem);
void phy_wakeup_init(void);
void phy_close_rf(void);
void phy_xpd_tsens(void);
void phy_param_track_tot(_Bool wifi, _Bool bt);
extern const uint8_t wifi_phy_init_data[128];

#define CAL_SIZE        1904            /* esp_phy_calibration_data_t (its MAC at 4) */
#define CAL_FULL        2               /* PHY_RF_CAL_FULL */
#define DIG_REGS        (21 * 4)        /* SOC_PHY_DIG_REGS_MEM_SIZE */

static int phy_users, phy_calibrated, dig_stored;
static uint32_t *dig_regs;
static struct rtos_timer pll_timer;

static void pll_track(void *arg)
{
    (void)arg;
    uint32_t ps = irq_save();
    phy_param_track_tot(1, 0);
    irq_restore(ps);
}

static void phy_calibrate(void)
{
    kprintf("wifi: PHY %s, calibrating\n", get_phy_version_str());
    phy_init_param_set(1);              /* (SOC_PHY_COMBO_MODULE: Wi-Fi and Bluetooth's radio) */
    uint8_t *cal = kzalloc(CAL_SIZE);
    if (!cal) {
        kprintf("wifi: no memory for the PHY's calibration\n");
        return;
    }
    wifi_read_mac(cal + 4, 0);
    phy_bbpll_en_usb(1);                /* (CONFIG_ESP_PHY_ENABLE_USB: the USB PHY's PLL kept) */
    int r = register_chipv7_phy(wifi_phy_init_data, cal, CAL_FULL);
    kfree(cal);                         /* (libphy keeps its own copy) */
    kprintf("wifi: PHY calibrated (%d)\n", r);
}

void wifi_phy_enable(void)
{
    if (phy_users++)
        return;
    wifi_common_clock(1);
    wifi_phy_module(1);
    if (!phy_calibrated) {
        phy_calibrate();
        phy_calibrated = 1;
    } else {
        phy_wakeup_init();
        if (dig_stored && dig_regs)
            phy_dig_reg_backup(0, dig_regs);
    }
    if (!pll_timer.fn)
        rtos_timer_init(&pll_timer, pll_track, 0);
    rtos_timer_arm_us(&pll_timer, 1000000, 1);   /* (CONFIG_ESP_PHY_PLL_TRACK_PERIOD_MS) */
    wifi_phy_module(0);
}

void wifi_phy_disable(void)
{
    if (phy_users == 0 || --phy_users)
        return;
    rtos_timer_disarm(&pll_timer);
    if (dig_regs) {
        phy_dig_reg_backup(1, dig_regs);
        dig_stored = 1;
    }
    phy_close_rf();
    phy_xpd_tsens();
    wifi_common_clock(0);
}

/* ---- the crypto the libraries call (wpa_crypto_funcs_t, ESP-IDF's
   types; lib/wcrypto.c's work). CCMP's buffers are kmalloc's: the
   libraries free them with the table's free ---- */
static int wc_hmac_sha256_vector(const uint8_t *key, int key_len, int n, const uint8_t *addr[], const int *len,
                                 uint8_t *mac)
{
    size_t l[8];
    if (n < 0 || n > 8 || key_len < 0)
        return -1;
    for (int i = 0; i < n; i++)
        l[i] = (size_t)len[i];
    hmac_sha256_vector(key, (size_t)key_len, (size_t)n, addr, l, mac);
    return 0;
}

static int wc_pbkdf2_sha1(const char *pass, const char *ssid, unsigned ssid_len, int iterations, uint8_t *buf,
                          unsigned buflen)
{
    pbkdf2_sha1(pass, (const uint8_t *)ssid, ssid_len, iterations, buf, buflen);
    return 0;
}

static int wc_cbc_encrypt(const uint8_t *key, const uint8_t *iv, uint8_t *data, int len)
{
    return len < 0 ? -1 : aes128_cbc_encrypt(key, iv, data, (size_t)len);
}

static int wc_cbc_decrypt(const uint8_t *key, const uint8_t *iv, uint8_t *data, int len)
{
    return len < 0 ? -1 : aes128_cbc_decrypt(key, iv, data, (size_t)len);
}

static int wc_omac1(const uint8_t *key, const uint8_t *data, size_t len, uint8_t *mic)
{
    aes128_cmac(key, data, len, mic);
    return 0;
}

static uint8_t *wc_ccmp_decrypt(const uint8_t *tk, const uint8_t *hdr, const uint8_t *data, size_t data_len,
                                size_t *decrypted_len, _Bool espnow)
{
    if (data_len < 16)
        return 0;
    uint8_t *plain = kmalloc(data_len);
    if (!plain)
        return 0;
    long n = ccmp_open(tk, hdr, data, data_len, espnow, plain);
    if (n < 0) {
        kfree(plain);
        return 0;
    }
    *decrypted_len = (size_t)n;
    return plain;
}

static uint8_t *wc_ccmp_encrypt(const uint8_t *tk, uint8_t *frame, size_t len, size_t hdrlen, uint8_t *pn,
                                int keyid, size_t *encrypted_len)
{
    if (len < hdrlen)
        return 0;
    uint8_t *crypt = kmalloc(len + 16);
    if (!crypt)
        return 0;
    size_t n = ccmp_seal(tk, frame, len, hdrlen, pn, keyid, crypt);
    if (!n) {
        kfree(crypt);
        return 0;
    }
    *encrypted_len = n;
    return crypt;
}

static int wc_gmac(const uint8_t *key, size_t keylen, const uint8_t *iv, size_t iv_len, const uint8_t *aad,
                   size_t aad_len, uint8_t *mic)
{
    if (keylen != 16)
        return -1;                      /* (BIP-GMAC-256: not asked for, feature_caps 0) */
    aes128_gmac(key, iv, iv_len, aad, aad_len, mic);
    return 0;
}

static int wc_sha256_vector(size_t n, const uint8_t *addr[], const size_t *len, uint8_t *buf)
{
    sha256_vector(n, addr, len, buf);
    return 0;
}

static const void *const wpa_crypto[9] = {
    (const void *)wc_hmac_sha256_vector, (const void *)wc_pbkdf2_sha1, (const void *)wc_cbc_encrypt,
    (const void *)wc_cbc_decrypt, (const void *)wc_omac1, (const void *)wc_ccmp_decrypt,
    (const void *)wc_ccmp_encrypt, (const void *)wc_gmac, (const void *)wc_sha256_vector,
};

/* ---- the start ---- */
static struct wifi_init_config cfg;

static int wifi_started;
static char sta_ssid[33], sta_psk[65];
static int wpa_register(void);

static int wifi_up(void)
{
    if (wifi_started)
        return 0;                       /* (ktest=wifi and wifi.ssid= both) */
    if (rtos_start() < 0)
        return -1;
    cfg.osi_funcs = &g_wifi_osi_funcs;
    cfg.crypto[0] = (const void *)(uintptr_t)44;   /* sizeof(wpa_crypto_funcs_t) */
    cfg.crypto[1] = (const void *)(uintptr_t)1;    /* ESP_WIFI_CRYPTO_VERSION */
    for (int i = 0; i < 9; i++)
        cfg.crypto[2 + i] = wpa_crypto[i];
    cfg.static_rx_buf_num = 10;
    cfg.dynamic_rx_buf_num = 32;
    cfg.tx_buf_type = 1;                /* dynamic */
    cfg.static_tx_buf_num = 0;
    cfg.dynamic_tx_buf_num = 32;
    cfg.rx_mgmt_buf_type = 0;
    cfg.rx_mgmt_buf_num = 5;
    cfg.cache_tx_buf_num = 0;
    cfg.csi_enable = 0;
    cfg.ampdu_rx_enable = 1;
    cfg.ampdu_tx_enable = 1;
    cfg.amsdu_tx_enable = 0;
    cfg.nvs_enable = 0;                 /* (ESP-IDF's default 1: no NVS here) */
    cfg.nano_enable = 0;
    cfg.rx_ba_win = 6;
    cfg.wifi_task_core_id = 0;
    cfg.beacon_max_len = 752;
    cfg.mgmt_sbuf_num = 32;
    cfg.feature_caps = 0;               /* (ESP-IDF's 0xA1: SAE, GMAC, enterprise; they need the crypto calls) */
    cfg.sta_disconnected_pm = 1;
    cfg.espnow_max_encrypt_num = 7;
    cfg.tx_hetb_queue_num = 1;
    cfg.dump_hesigb_enable = 0;
    cfg.magic = 0x1F2F3F4F;             /* WIFI_INIT_CONFIG_MAGIC */
    int r = esp_wifi_init_internal(&cfg);
    if (r) {
        kprintf("wifi: init: error %#x\n", r);
        return -1;
    }
    if (!dig_regs)                      /* esp_phy_modem_init: DMA-capable, internal */
        dig_regs = kmalloc(DIG_REGS);
    if (sta_psk[0] && wpa_register() < 0)   /* (as esp_wifi_init: the supplicant after the libraries' init) */
        return -1;
    if ((r = esp_wifi_set_mode(1)) != 0 || (r = esp_wifi_start()) != 0) {   /* WIFI_MODE_STA */
        kprintf("wifi: start: error %#x\n", r);
        return -1;
    }
    wifi_started = 1;
    return 0;
}

/* ---- the station: wlan0 ---- */
#define WIFI_IF_STA     0
#define EV_CONNECTED    4               /* WIFI_EVENT_STA_CONNECTED */
#define EV_DISCONNECTED 5
#define CONF_SIZE       512             /* (wifi_config_t is smaller: the rest zero) */
#define TX_SLOTS        4
#define FRAME_MAX       1600

static struct netdev *wlan;
static volatile int associated, lost;
static uint8_t *tx_slot[TX_SLOTS];
static volatile uint8_t tx_busy[TX_SLOTS];
static struct rtos_queue *tx_q;
static uint16_t tx_len[TX_SLOTS];

int wifi_param(const char *w)
{
    char *to = sta_ssid;
    size_t max = 32;
    if (memcmp(w, "psk=", 4) == 0) {
        w += 4;
        to = sta_psk;
        max = 64;
    } else if (memcmp(w, "ssid=", 5) == 0) {
        w += 5;
    } else {
        return -1;
    }
    size_t n = strlen(w);
    if (n == 0 || n > max || (to == sta_psk && n < 8))
        return -1;
    memcpy(to, w, n + 1);
    return 0;
}

/* ---- WPA2-PSK: lib/wpa.c behind the libraries' struct wpa_funcs ---- */
#define WPA_FUNCS       27              /* (ESP-IDF v6.0.1's entries, in its order) */
enum { F_STA_INIT, F_STA_DEINIT, F_STA_CONNECT, F_STA_CONNECTED, F_STA_DISCONNECTED, F_STA_RX_EAPOL,
       F_STA_IN_4WAY, F_CONFIG_PARSE_STRING = 14, F_PARSE_WPA_IE = 15, F_MICHAEL_MIC_FAILURE = 17,
       F_CONFIG_DONE = 22, F_CLEAR_PMKSA = 25, F_CONFIG_RELOAD = 26 };
#define APPIE_RSN       4               /* WIFI_APPIE_RSN */
#define ALG_CCMP        3               /* WIFI_WPA_ALG_CCMP */
#define CIPHER_CCMP     4               /* WIFI_CIPHER_TYPE_CCMP (the public numbering) */
#define CIPHER_TKIP_CCMP 5
#define KEY_FLAG_RX     (1 << 2)
#define KEY_FLAG_TX     (1 << 3)
#define KEY_FLAG_GROUP  (1 << 4)
#define KEY_FLAG_PAIRWISE (1 << 5)
#define REASON_4WAY_FAILED 15           /* (4-way handshake timeout: what a refused frame ends in) */

static void *wpa_cb[WPA_FUNCS];
static struct wpa_sta wsta;
static uint8_t sta_pmk[32];
static volatile int wpa_pending;        /* WPA_INSTALL_* to do when our answer is out */

static _Bool w_true(void) { return 1; }
static void w_nothing(void) {}
static int w_zero(uint16_t u) { (void)u; return 0; }

static int w_connect(uint8_t *bssid)
{
    if (!esp_wifi_sta_prof_is_rsn_internal())
        return -1;
    uint8_t pc = esp_wifi_sta_get_pairwise_cipher_internal(), gc = esp_wifi_sta_get_group_cipher_internal();
    if ((pc != CIPHER_CCMP && pc != CIPHER_TKIP_CCMP) || gc != CIPHER_CCMP) {
        kprintf("wifi: wlan0: the network's ciphers (%u, group %u): CCMP only here\n", pc, gc);
        return -1;
    }
    uint8_t me[6], ie[WPA_RSN_IE_LEN];
    esp_wifi_get_macaddr_internal(0, me);
    wpa_start(&wsta, sta_pmk, bssid, me);
    wpa_pending = 0;
    wpa_rsn_ie(ie);
    return esp_wifi_set_appie_internal(APPIE_RSN, ie, WPA_RSN_IE_LEN, 1) == 0 ? 0 : -1;
}

static void w_connected(uint8_t *bssid) { (void)bssid; }

static void w_disconnected(uint8_t reason)
{
    (void)reason;
    memset(&wsta, 0, sizeof wsta);      /* (WPA_IDLE: its frames ignored until the next connect) */
    wpa_pending = 0;
}

static int w_rx_eapol(uint8_t *src, uint8_t *buf, uint32_t len)
{
    uint8_t nonce[32], frame[14 + 256];
    size_t rl = 0;
    if (memcmp(src, wsta.aa, 6) != 0)
        return -1;
    random_bytes(nonce, sizeof nonce);
    int r = wpa_rx(&wsta, buf, len, nonce, frame + 14, &rl);
    if (r < 0) {
        kprintf("wifi: wlan0: an EAPOL-Key frame refused (a wrong passphrase?)\n");
        if (wsta.state != WPA_DONE)
            esp_wifi_deauthenticate_internal(REASON_4WAY_FAILED);
        return -1;
    }
    if (!(r & WPA_SEND))
        return 0;
    memcpy(frame, wsta.aa, 6);          /* to the AP, from us, 802.1X */
    memcpy(frame + 6, wsta.spa, 6);
    frame[12] = 0x88;
    frame[13] = 0x8e;
    wpa_pending = r & (WPA_INSTALL_PTK | WPA_INSTALL_GTK | WPA_COMPLETE);
    return esp_wifi_internal_tx(WIFI_IF_STA, frame, (uint16_t)(14 + rl)) == 0 ? 0 : -1;
}

/* our answer out (the keys go in only then, as ESP-IDF's supplicant does:
   message 4 must leave unencrypted) */
static void w_txdone(uint8_t *payload, size_t len, _Bool failed)
{
    (void)payload, (void)len;
    int p = wpa_pending;
    if (!p || failed)
        return;
    wpa_pending = 0;
    uint8_t zero[8] = { 0 };
    if (p & WPA_INSTALL_PTK)
        esp_wifi_set_sta_key_internal(ALG_CCMP, wsta.aa, 0, 1, zero, 8, wsta.tk, 16,
                                      KEY_FLAG_PAIRWISE | KEY_FLAG_RX | KEY_FLAG_TX);
    if (p & WPA_INSTALL_GTK)
        esp_wifi_set_sta_key_internal(ALG_CCMP, wsta.aa, wsta.gtk_idx, wsta.gtk_tx, wsta.gtk_rsc, 6, wsta.gtk,
                                      wsta.gtk_len, KEY_FLAG_GROUP | KEY_FLAG_RX);
    if (p & WPA_COMPLETE) {
        esp_wifi_auth_done_internal();
        kprintf("wifi: wlan0: WPA2 keys in place\n");
    }
}

static _Bool w_in_4way(void) { return wsta.state == WPA_PTK_TAKEN; }

/* cipher bits to the public numbering (wifi_cipher_type_t) */
static int public_cipher(int c)
{
    switch (c) {
    case WPA_CIPHER_NONE: return 0;
    case WPA_CIPHER_WEP40: return 1;
    case WPA_CIPHER_WEP104: return 2;
    case WPA_CIPHER_TKIP: return 3;
    case WPA_CIPHER_CCMP: return 4;
    case WPA_CIPHER_CCMP | WPA_CIPHER_TKIP: return 5;
    case WPA_CIPHER_AES_128_CMAC: return 6;
    case WPA_CIPHER_SMS4: return 7;
    case WPA_CIPHER_GCMP: return 8;
    case WPA_CIPHER_GCMP_256: return 9;
    case WPA_CIPHER_BIP_GMAC_128: return 10;
    case WPA_CIPHER_BIP_GMAC_256: return 11;
    }
    return 12;                          /* WIFI_CIPHER_TYPE_UNKNOWN */
}

struct wifi_wpa_ie { int proto, pairwise_cipher, group_cipher, key_mgmt, capabilities; size_t num_pmkid;
                     const uint8_t *pmkid; int mgmt_group_cipher; uint8_t rsnxe_capa; };

static int w_parse_ie(const uint8_t *ie, size_t len, struct wifi_wpa_ie *d)
{
    struct wpa_ie_info i;
    int r = wpa_parse_rsn(ie, len, &i);
    memset(d, 0, sizeof *d);
    d->proto = i.proto;
    d->pairwise_cipher = public_cipher(i.pairwise);
    d->group_cipher = public_cipher(i.group);
    d->key_mgmt = i.key_mgmt;
    d->capabilities = i.capabilities;
    d->mgmt_group_cipher = public_cipher(i.mgmt_group);
    return r;
}

/* a configuration string: "quoted" or hex, into a new buffer (the
   libraries free it) */
static char *w_parse_string(const char *v, size_t *len)
{
    size_t n = strlen(v);
    char *o = kmalloc(n + 1);
    if (!o)
        return 0;
    if (n >= 2 && v[0] == '"' && v[n - 1] == '"') {
        memcpy(o, v + 1, n - 2);
        *len = n - 2;
    } else {
        if (n % 2 || hexstr2bin(v, (uint8_t *)o, n / 2) < 0) {
            kfree(o);
            return 0;
        }
        *len = n / 2;
    }
    o[*len] = 0;
    return o;
}

static int wpa_register(void)
{
    kprintf("wifi: wlan0: WPA2-PSK, the key from the passphrase\n");
    if (wpa_psk(sta_psk, (const uint8_t *)sta_ssid, strlen(sta_ssid), sta_pmk) < 0) {
        kprintf("wifi: wlan0: wifi.psk: 8..63 printable characters, or 64 hex digits\n");
        return -1;
    }
    wpa_cb[F_STA_INIT] = (void *)w_true;
    wpa_cb[F_STA_DEINIT] = (void *)w_true;
    wpa_cb[F_STA_CONNECT] = (void *)w_connect;
    wpa_cb[F_STA_CONNECTED] = (void *)w_connected;
    wpa_cb[F_STA_DISCONNECTED] = (void *)w_disconnected;
    wpa_cb[F_STA_RX_EAPOL] = (void *)w_rx_eapol;
    wpa_cb[F_STA_IN_4WAY] = (void *)w_in_4way;
    wpa_cb[F_CONFIG_PARSE_STRING] = (void *)w_parse_string;
    wpa_cb[F_PARSE_WPA_IE] = (void *)w_parse_ie;
    wpa_cb[F_MICHAEL_MIC_FAILURE] = (void *)w_zero;
    wpa_cb[F_CONFIG_DONE] = (void *)w_nothing;
    wpa_cb[F_CLEAR_PMKSA] = (void *)w_nothing;
    wpa_cb[F_CONFIG_RELOAD] = (void *)w_nothing;
    if (esp_wifi_register_eapol_txdonecb_internal(w_txdone) != 0 || esp_wifi_register_wpa_cb_internal(wpa_cb) != 0) {
        kprintf("wifi: wlan0: the supplicant not registered\n");
        return -1;
    }
    kprintf("wifi: wlan0: the supplicant registered\n");
    return 0;
}

static int sta_rx(void *buffer, uint16_t len, void *eb)
{
    if (wlan && len <= FRAME_MAX) {
        uint32_t ps = irq_save();       /* (as a card's interrupt calls it) */
        net_rx(wlan, buffer, len);
        irq_restore(ps);
    } else if (wlan)
        wlan->rx_dropped++;
    if (eb)
        esp_wifi_internal_free_rx_buffer(eb);
    return 0;
}

/* any context: a copy in a free slot, the sender told */
static int sta_send(struct netdev *d, const void *frame, size_t len)
{
    if (!associated || len > FRAME_MAX) {
        d->tx_dropped++;
        return -1;
    }
    uint32_t ps = irq_save();
    int s = -1;
    for (int i = 0; i < TX_SLOTS; i++)
        if (!tx_busy[i]) {
            tx_busy[i] = 1;
            s = i;
            break;
        }
    irq_restore(ps);
    if (s < 0) {
        d->tx_dropped++;
        return -1;
    }
    memcpy(tx_slot[s], frame, len);
    tx_len[s] = (uint16_t)len;
    uint8_t item = (uint8_t)s;
    int woke = 0;
    if (!rtos_queue_send_isr(tx_q, &item, &woke)) {
        tx_busy[s] = 0;
        d->tx_dropped++;
        return -1;
    }
    d->tx_packets++;
    d->tx_bytes += len;
    return 0;
}

static void sta_sender(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t s;
        if (!rtos_queue_recv(tx_q, &s, 0xFFFFFFFFu) || s >= TX_SLOTS)
            continue;
        if (associated && esp_wifi_internal_tx(WIFI_IF_STA, tx_slot[s], tx_len[s]) != 0)
            wlan->tx_dropped++;
        tx_busy[s] = 0;
    }
}

/* (the libraries' task: nothing here may wait on it) */
static void sta_event(const char *base, int32_t id, void *data, size_t len)
{
    (void)base, (void)data, (void)len;
    if (id == EV_CONNECTED) {
        associated = 1;
        if (wlan)
            wlan->nocarrier = 0;
        kprintf("wifi: wlan0 associated with \"%s\"\n", sta_ssid);
    } else if (id == EV_DISCONNECTED) {
        if (associated)
            kprintf("wifi: wlan0 lost \"%s\"\n", sta_ssid);
        associated = 0;
        lost = 1;
        if (wlan)
            wlan->nocarrier = 1;
    }
}

static int sta_nap;

static void sta_sleep_ms(uint32_t ms)
{
    sleep_nointr_until(&sta_nap, ticks + rtos_ms_to_ticks(ms));
}

static void sta_main(void *arg)
{
    (void)arg;
    for (int i = 0; i < TX_SLOTS; i++)
        if (!(tx_slot[i] = kmalloc(FRAME_MAX))) {
            kprintf("wifi: wlan0: no memory\n");
            return;
        }
    if (!(tx_q = rtos_queue_new(TX_SLOTS, 1)) || !(wlan = netdev_new("wlan"))) {
        kprintf("wifi: wlan0: not made\n");
        return;
    }
    wifi_read_mac(wlan->mac, 0);
    static const uint8_t none[6];
    if (!memcmp(wlan->mac, none, 6)) {  /* (a blank efuse, QEMU's: random, locally administered, as Linux's) */
        random_bytes(wlan->mac, 6);
        wlan->mac[0] = (uint8_t)((wlan->mac[0] & 0xFE) | 0x02);
    }
    wlan->nocarrier = 1;
    wlan->send = sta_send;
    wifi_event_hook = sta_event;
    const uint8_t *m = wlan->mac;
    kprintf("wifi: %s %02x:%02x:%02x:%02x:%02x:%02x, for \"%s\"\n", wlan->name, m[0], m[1], m[2], m[3], m[4], m[5],
            sta_ssid);
    if (wifi_up() < 0)
        return;
    if (!kthread_create(sta_sender, 0, "wifi-tx", 0)) {
        kprintf("wifi: wlan0: no sender\n");
        return;
    }
    uint8_t *conf = kzalloc(CONF_SIZE);
    if (!conf)
        return;
    memcpy(conf, sta_ssid, strlen(sta_ssid));      /* wifi_sta_config_t: ssid[32], password[64], ... (the rest zero) */
    memcpy(conf + 32, sta_psk, strlen(sta_psk));
    int r = esp_wifi_internal_reg_rxcb(WIFI_IF_STA, sta_rx);
    if (r || (r = esp_wifi_set_config(WIFI_IF_STA, conf)) != 0) {
        kprintf("wifi: wlan0: configured: error %#x\n", r);
        kfree(conf);
        return;
    }
    kfree(conf);
    for (;;) {                          /* connect; again 5 s after each loss */
        lost = 0;
        if ((r = esp_wifi_connect_internal()) != 0)
            kprintf("wifi: wlan0: connect: error %#x\n", r);
        while (!lost && r == 0)
            sta_sleep_ms(1000);
        sta_sleep_ms(5000);
    }
}

void rainyday_wlan_start(void)
{
    if (sta_ssid[0] && !kthread_create(sta_main, 0, "wifi-sta", 0))
        kprintf("wifi: wlan0: no thread\n");
}

static void scan_main(void *arg)
{
    (void)arg;
    uint8_t mac[6];
    wifi_read_mac(mac, 0);
    kprintf("wifi: station %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    if (wifi_up() < 0) {
        kprintf("ktest: wifi FAILED (not started)\n");
        return;
    }
    int r = esp_wifi_scan_start(0, 1);
    uint16_t n = 0;
    if (r || esp_wifi_scan_get_ap_num(&n)) {
        kprintf("ktest: wifi FAILED (scan: error %#x)\n", r);
        return;
    }
    uint16_t got = n > 20 ? 20 : n;
    uint8_t *recs = kzalloc((size_t)got * AP_SIZE + 1);
    if (!recs || esp_wifi_scan_get_ap_records(&got, recs)) {
        kprintf("ktest: wifi FAILED (records)\n");
        return;
    }
    for (int i = 0; i < got; i++) {
        uint8_t *a = recs + i * AP_SIZE;
        kprintf("wifi: %2d. channel %2u, %4d dBm, auth %u, \"%.32s\"\n", i + 1, a[AP_CHAN], (int8_t)a[AP_RSSI],
                *(uint32_t *)(a + AP_AUTH), (const char *)(a + AP_SSID));
    }
    kfree(recs);
    kprintf("ktest: wifi ok (%u networks)\n", n);
}

/* ktest=wcrypto: lib/wcrypto.c as this compiler built it for this CPU,
   on known answers (tools/wcryptotest.sh checks it at length on the host) */
static int hexeq(const uint8_t *p, const char *hex)
{
    for (size_t i = 0; hex[2 * i]; i++) {
        unsigned v = 0;
        for (int k = 0; k < 2; k++) {
            char c = hex[2 * i + (size_t)k];
            v = v << 4 | (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10);
        }
        if (p[i] != v)
            return 0;
    }
    return 1;
}

int wcrypto_ktest(void)
{
    int bad = 0;
    uint8_t out[80], key[16];
    struct sha1 s;
    sha1_init(&s);
    sha1_update(&s, "abc", 3);
    sha1_final(&s, out);
    if (!hexeq(out, "a9993e364706816aba3e25717850c26c9cd0d89d"))
        bad |= 1;
    const uint8_t *a[1] = { (const uint8_t *)"abc" };
    size_t l[1] = { 3 };
    sha256_vector(1, a, l, out);
    if (!hexeq(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"))
        bad |= 2;
    for (int i = 0; i < 16; i++)
        key[i] = (uint8_t)i;
    uint8_t blk[16], iv[16] = { 0 };
    for (int i = 0; i < 16; i++)
        blk[i] = (uint8_t)(i * 0x11);
    aes128_cbc_encrypt(key, iv, blk, 16);
    if (!hexeq(blk, "69c4e0d86a7b0430d8cdb78070b4c55a"))
        bad |= 4;
    aes128_cbc_decrypt(key, iv, blk, 16);
    if (blk[15] != 0xff)
        bad |= 8;
    pbkdf2_sha1("password", (const uint8_t *)"IEEE", 4, 4096, out, 32);
    if (!hexeq(out, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"))
        bad |= 16;
    uint8_t frame[24 + 8 + 16];
    frame[0] = 0x08, frame[1] = 0x01;
    for (int i = 2; i < 24; i++)
        frame[i] = (uint8_t)(0x1e + i);
    memcpy(frame + 32, "rainyday wcrypto", 16);
    const uint8_t pn[6] = { 0, 0, 0, 0, 0, 1 };
    size_t n = ccmp_seal(key, frame, 24 + 16, 24, pn, 0, out);
    if (n != 56 || !hexeq(out, "0841202122232425262728292a2b2c2d2e2f303132333435010000200000000073e629d1412002b8"
                                "9c874fbe503807e4885ac3f45878e8a4"))
        bad |= 32;
    uint8_t plain[16];
    if (ccmp_open(key, out, out + 24, 32, 0, plain) != 16 || memcmp(plain, "rainyday wcrypto", 16))
        bad |= 64;
    out[40] ^= 1;
    if (ccmp_open(key, out, out + 24, 32, 0, plain) != -1)
        bad |= 128;
    kprintf("ktest: wcrypto %s (%#x)\n", bad ? "FAILED" : "ok", bad);
    return 0;
}

int wifi_ktest(void)
{
    return kthread_create(scan_main, 0, "wifi-scan", 0) ? 0 : -1;
}
