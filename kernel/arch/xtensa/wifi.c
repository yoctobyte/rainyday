/* Rainyday Xtensa (ESP32-S3): Wi-Fi with Espressif's libraries (ticket
   0068), built when WIFI_BLOBS= names the directory
   tools/esp32-wifi-blobs.sh fills (the libraries, rom-wifi.ld). What
   ESP-IDF's open esp_wifi_init does that a scan needs, its init config
   (ESP-IDF v6.0.1's wifi_init_config_t, 152 bytes, with its S3 defaults
   read from its own macro), and what the libraries call outside the OS
   table. ktest=wifi: start the radio, scan, list what answers. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "asm/cpu.h"
#include "../../proc.h"
#include "../../rtos.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "wifi_osi.h"

/* ---- the libraries' API (esp_wifi.h, esp_private/wifi.h) ---- */
int esp_wifi_init_internal(const void *config);
int esp_wifi_set_mode(int mode);
int esp_wifi_start(void);
int esp_wifi_scan_start(const void *config, _Bool block);
int esp_wifi_scan_get_ap_num(uint16_t *n);
int esp_wifi_scan_get_ap_records(uint16_t *n, void *records);

/* wifi_init_config_t: offsets as ESP-IDF's (checked with its header) */
struct wifi_init_config {
    void *osi_funcs;
    uint32_t crypto[11];                /* wpa_crypto_funcs_t: size, version, 9 calls (none: no WPA yet) */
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

/* ---- the start ---- */
static struct wifi_init_config cfg;

static int wifi_up(void)
{
    if (rtos_start() < 0)
        return -1;
    cfg.osi_funcs = &g_wifi_osi_funcs;
    cfg.crypto[0] = 44;                 /* sizeof(wpa_crypto_funcs_t) */
    cfg.crypto[1] = 1;                  /* ESP_WIFI_CRYPTO_VERSION */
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
    if ((r = esp_wifi_set_mode(1)) != 0 || (r = esp_wifi_start()) != 0) {   /* WIFI_MODE_STA */
        kprintf("wifi: start: error %#x\n", r);
        return -1;
    }
    return 0;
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

int wifi_ktest(void)
{
    return kthread_create(scan_main, 0, "wifi-scan", 0) ? 0 : -1;
}
