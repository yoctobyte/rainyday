/* Rainyday Xtensa (ESP32-S3): the Wi-Fi libraries' OS table, wifi_osi.c.
   ESP-IDF v6.0.1's wifi_osi_funcs_t for the S3 (version 8): 118 entries
   between _version and _magic, in its order; each one a pointer here
   (wifi_osi.c sets them, and the library calls them by its own types). */
#ifndef RAINYDAY_XTENSA_WIFI_OSI_H
#define RAINYDAY_XTENSA_WIFI_OSI_H
#include <stdint.h>

struct wifi_osi_funcs {
    int32_t _version;
    void *_env_is_chip;
    void *_set_intr;
    void *_clear_intr;
    void *_set_isr;
    void *_ints_on;
    void *_ints_off;
    void *_is_from_isr;
    void *_spin_lock_create;
    void *_spin_lock_delete;
    void *_wifi_int_disable;
    void *_wifi_int_restore;
    void *_task_yield_from_isr;
    void *_semphr_create;
    void *_semphr_delete;
    void *_semphr_take;
    void *_semphr_give;
    void *_wifi_thread_semphr_get;
    void *_mutex_create;
    void *_recursive_mutex_create;
    void *_mutex_delete;
    void *_mutex_lock;
    void *_mutex_unlock;
    void *_queue_create;
    void *_queue_delete;
    void *_queue_send;
    void *_queue_send_from_isr;
    void *_queue_send_to_back;
    void *_queue_send_to_front;
    void *_queue_recv;
    void *_queue_msg_waiting;
    void *_event_group_create;
    void *_event_group_delete;
    void *_event_group_set_bits;
    void *_event_group_clear_bits;
    void *_event_group_wait_bits;
    void *_task_create_pinned_to_core;
    void *_task_create;
    void *_task_delete;
    void *_task_delay;
    void *_task_ms_to_tick;
    void *_task_get_current_task;
    void *_task_get_max_priority;
    void *_malloc;
    void *_free;
    void *_event_post;
    void *_get_free_heap_size;
    void *_rand;
    void *_dport_access_stall_other_cpu_start_wrap;
    void *_dport_access_stall_other_cpu_end_wrap;
    void *_wifi_apb80m_request;
    void *_wifi_apb80m_release;
    void *_phy_disable;
    void *_phy_enable;
    void *_phy_update_country_info;
    void *_read_mac;
    void *_timer_arm;
    void *_timer_disarm;
    void *_timer_done;
    void *_timer_setfn;
    void *_timer_arm_us;
    void *_wifi_reset_mac;
    void *_wifi_clock_enable;
    void *_wifi_clock_disable;
    void *_wifi_rtc_enable_iso;
    void *_wifi_rtc_disable_iso;
    void *_esp_timer_get_time;
    void *_nvs_set_i8;
    void *_nvs_get_i8;
    void *_nvs_set_u8;
    void *_nvs_get_u8;
    void *_nvs_set_u16;
    void *_nvs_get_u16;
    void *_nvs_open;
    void *_nvs_close;
    void *_nvs_commit;
    void *_nvs_set_blob;
    void *_nvs_get_blob;
    void *_nvs_erase_key;
    void *_get_random;
    void *_get_time;
    void *_random;
    void *_slowclk_cal_get;
    void *_log_write;
    void *_log_writev;
    void *_log_timestamp;
    void *_malloc_internal;
    void *_realloc_internal;
    void *_calloc_internal;
    void *_zalloc_internal;
    void *_wifi_malloc;
    void *_wifi_realloc;
    void *_wifi_calloc;
    void *_wifi_zalloc;
    void *_wifi_create_queue;
    void *_wifi_delete_queue;
    void *_coex_init;
    void *_coex_deinit;
    void *_coex_enable;
    void *_coex_disable;
    void *_coex_status_get;
    void *_coex_condition_set;
    void *_coex_wifi_request;
    void *_coex_wifi_release;
    void *_coex_wifi_channel_set;
    void *_coex_event_duration_get;
    void *_coex_pti_get;
    void *_coex_schm_status_bit_clear;
    void *_coex_schm_status_bit_set;
    void *_coex_schm_interval_set;
    void *_coex_schm_interval_get;
    void *_coex_schm_curr_period_get;
    void *_coex_schm_curr_phase_get;
    void *_coex_schm_process_restart;
    void *_coex_schm_register_cb;
    void *_coex_register_start_cb;
    void *_coex_schm_flexible_period_set;
    void *_coex_schm_flexible_period_get;
    void *_coex_schm_get_phase_by_idx;
    int32_t _magic;
};
extern struct wifi_osi_funcs g_wifi_osi_funcs;
int wifi_read_mac(uint8_t *mac, unsigned int type);     /* 0: the station's, 1: the access point's */
extern int wifi_log_level;
int wifi_ktest(void);
int wcrypto_ktest(void);                 /* ktest=wcrypto: -1 without the Wi-Fi libraries */
int wifi_param(const char *w);           /* "ssid=..." or "psk=..." (wifi.ssid=, wifi.psk=): -1 when it cannot be */
void rainyday_wlan_start(void);           /* wlan0, when wifi.ssid= was given */
extern void (*wifi_event_hook)(const char *base, int32_t id, void *data, size_t len);   /* wifi_osi.c: the events, told */
void wifi_phy_enable(void);             /* wifi.c: the PHY started (calibrated the first time); wifi_none.c: nothing */
void wifi_phy_disable(void);
void wifi_common_clock(int on);         /* wifi_osi.c: the radio's shared clocks, counted */
void wifi_phy_module(int on);           /* the PHY's own while it starts */                    /* wifi.c (WIFI_BLOBS=), else wifi_none.c: -1 */
#endif
