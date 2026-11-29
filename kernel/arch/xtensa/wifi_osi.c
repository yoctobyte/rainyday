/* Rainyday Xtensa (ESP32-S3): the OS table Espressif's Wi-Fi libraries
   call (ticket 0068). Its layout is ESP-IDF v6.0.1's wifi_osi_funcs_t
   (esp_wifi/include/esp_private/wifi_os_adapter.h, version 8) for the S3,
   field for field: the library checks it against a sum of that header, so
   the fetched libraries (tools/esp32-wifi-blobs.sh) and this table must be
   of the same version. Times are kernel ticks (HZ); 0xFFFFFFFF waits for
   ever; take, send and receive return 1 or 0 as FreeRTOS's do.
   Built on rtos.c and kernel threads; the radio's own parts (its clocks,
   the PHY) come with the library's start, later. The Bluetooth
   coexistence entries return 0, as ESP-IDF's do without Bluetooth. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "asm/io.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "../../proc.h"
#include "../../rtos.h"
#include "../../kmalloc.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "wifi_osi.h"

extern int xtensa_irq_depth;            /* irq.c */
int xtensa_int_bind(int n, void (*fn)(void *), void *arg);
void xtensa_int_route(int source, int n);
void xtensa_ints_on(uint32_t mask);
void xtensa_ints_off(uint32_t mask);
uint64_t clock_ns(void);                /* clock.c */
int arch_random_word(uint64_t *v);      /* cpuinfo.c */

#define EFUSE_MAC0      0x60007044u     /* EFUSE_RD_MAC_SPI_SYS_0: the MAC's low 4 bytes, reversed */
#define EFUSE_MAC1      0x60007048u     /* (its low 16 bits: the other 2) */
#define RTC_STORE1      0x60008054u     /* RTC_SLOW_CLK_CAL_REG: the slow clock's calibration */

#define ESP_OK                          0
#define ESP_FAIL                        (-1)
#define ESP_ERR_NVS_NOT_INITIALIZED     0x1101
#define ESP_ERR_NVS_NOT_FOUND           0x1102

int wifi_log_level = 2;                 /* ESP_LOG_WARN: errors and warnings shown */

/* ---- interrupts ---- */
static _Bool env_is_chip(void) { return 1; }

static void set_intr(int32_t cpu, uint32_t source, uint32_t num, int32_t prio)
{
    (void)cpu; (void)prio;
    xtensa_int_route((int)source, (int)num);
}

static void clear_intr(uint32_t source, uint32_t num) { (void)source; (void)num; }

static void set_isr(int32_t n, void *f, void *arg)
{
    if (xtensa_int_bind(n, (void (*)(void *))f, arg) < 0)
        kprintf("wifi: CPU interrupt %d is taken\n", (int)n);
}

static void ints_on(uint32_t mask) { xtensa_ints_on(mask); }
static void ints_off(uint32_t mask) { xtensa_ints_off(mask); }
static _Bool is_from_isr(void) { return xtensa_irq_depth > 0; }

/* one CPU, the kernel masked: the "spinlock" is the mask alone */
static void *spin_lock_create(void) { return kzalloc(sizeof(uint32_t)); }
static void spin_lock_delete(void *l) { kfree(l); }
static uint32_t int_disable(void *mux) { (void)mux; return irq_save(); }
static void int_restore(void *mux, uint32_t ps) { (void)mux; irq_restore(ps); }
static void yield_from_isr(void) { this_cpu->need_resched = 1; }

/* ---- semaphores, mutexes ---- */
static void *semphr_create(uint32_t max, uint32_t init) { return rtos_sem_new(max, init); }
static void semphr_delete(void *s) { rtos_sem_free(s); }
static int32_t semphr_take(void *s, uint32_t t) { return rtos_sem_take(s, t); }
static int32_t semphr_give(void *s) { return rtos_sem_give(s); }

static void *thread_semphr_get(void)
{
    struct proc *p = current;
    if (!p)
        return 0;
    if (!p->rtos_tsem)
        p->rtos_tsem = rtos_sem_new(1, 0);
    return p->rtos_tsem;
}

static void *mutex_create(void) { return rtos_mutex_new(); }
static void mutex_delete(void *m) { rtos_mutex_free(m); }
static int32_t mutex_lock(void *m) { return rtos_mutex_lock(m, RTOS_FOREVER); }
static int32_t mutex_unlock(void *m) { return rtos_mutex_unlock(m); }

/* ---- queues, event groups ---- */
static void *queue_create(uint32_t len, uint32_t size) { return rtos_queue_new(len, size); }
static void queue_delete(void *q) { rtos_queue_free(q); }
static int32_t queue_send(void *q, void *item, uint32_t t) { return rtos_queue_send(q, item, t, 0); }
static int32_t queue_send_front(void *q, void *item, uint32_t t) { return rtos_queue_send(q, item, t, 1); }

static int32_t queue_send_from_isr(void *q, void *item, void *hptw)
{
    int woke = 0;
    int r = rtos_queue_send_isr(q, item, &woke);
    if (hptw && woke)
        *(int32_t *)hptw = 1;
    return r;
}

static int32_t queue_recv(void *q, void *item, uint32_t t) { return rtos_queue_recv(q, item, t); }
static uint32_t queue_msg_waiting(void *q) { return rtos_queue_waiting(q); }

static void *event_group_create(void) { return rtos_events_new(); }
static void event_group_delete(void *e) { rtos_events_free(e); }
static uint32_t event_group_set_bits(void *e, uint32_t b) { return rtos_events_set(e, b); }
static uint32_t event_group_clear_bits(void *e, uint32_t b) { return rtos_events_clear(e, b); }
static uint32_t event_group_wait_bits(void *e, uint32_t b, int clear, int all, uint32_t t)
{
    return rtos_events_wait(e, b, clear, all, t);
}

/* the library's static queue (esp_private/wifi.h's wifi_static_queue_t):
   it reads the handle from the first word itself */
struct static_queue { void *handle; void *storage; };

static void *wifi_create_queue(int len, int size)
{
    struct static_queue *s = kzalloc(sizeof *s);
    if (s && !(s->handle = rtos_queue_new((uint32_t)len, (uint32_t)size))) {
        kfree(s);
        s = 0;
    }
    return s;
}

static void wifi_delete_queue(void *p)
{
    struct static_queue *s = p;
    if (s) {
        rtos_queue_free(s->handle);
        kfree(s);
    }
}

/* ---- tasks: kernel threads; FreeRTOS priority p (0..24) runs FIFO at p + 1 ---- */
#define MAX_PRIO 25

static int32_t task_create_pinned(void *fn, const char *name, uint32_t stack, void *arg, uint32_t prio,
                                  void *handle, uint32_t core)
{
    (void)core;                         /* (one CPU) */
    if (stack > 12 * 1024)
        kprintf("wifi: task %s asks for %u bytes of stack (16 KiB here)\n", name, stack);
    struct proc *p = kthread_create((void (*)(void *))fn, arg, name, (int)(prio >= MAX_PRIO ? MAX_PRIO : prio + 1));
    if (handle)
        *(void **)handle = p;
    return p ? 1 : 0;                   /* pdPASS */
}

static int32_t task_create(void *fn, const char *name, uint32_t stack, void *arg, uint32_t prio, void *handle)
{
    return task_create_pinned(fn, name, stack, arg, prio, handle, 0x7FFFFFFF);
}

static void task_delete(void *h)
{
    if (!h || h == current)
        kthread_exit();
    kprintf("wifi: a task deleted by another is left asleep\n");   /* (never seen yet) */
}

static int nap;

static void task_delay(uint32_t t)
{
    if (t)
        sleep_nointr_until(&nap, ticks + t);
}

static int32_t task_ms_to_tick(uint32_t ms) { return (int32_t)rtos_ms_to_ticks(ms); }
static void *task_get_current(void) { return current; }
static int32_t task_get_max_priority(void) { return MAX_PRIO; }

/* ---- memory: the kernel's heap is internal SRAM (DMA-capable), never PSRAM ---- */
static void *os_malloc(size_t n) { return kmalloc(n); }
static void os_free(void *p) { kfree(p); }
static void *os_realloc(void *p, size_t n) { return krealloc(p, n); }
static void *os_zalloc(size_t n) { return kzalloc(n); }
static void *os_calloc(size_t n, size_t size)
{
    if (size && n > (size_t)-1 / size)
        return 0;
    return kzalloc(n * size);
}
static uint32_t free_heap(void) { return (uint32_t)(frames_free() * PAGE_SIZE); }

/* ---- events: told to a hook (the network device, later), shown when asked for ---- */
const char *WIFI_EVENT = "WIFI_EVENT";  /* (ESP_EVENT_DEFINE_BASE: the library compares the pointer) */
void (*wifi_event_hook)(const char *base, int32_t id, void *data, size_t len);

static int32_t event_post(const char *base, int32_t id, void *data, size_t len, uint32_t t)
{
    (void)t;
    if (wifi_log_level >= 4)
        kprintf("wifi: event %s %d\n", base == WIFI_EVENT ? "WIFI_EVENT" : "?", (int)id);
    if (wifi_event_hook)
        wifi_event_hook(base, id, data, len);
    return ESP_OK;
}

/* ---- random numbers: the hardware RNG ---- */
static uint32_t os_rand(void)
{
    uint64_t v;
    arch_random_word(&v);
    return (uint32_t)v;
}
static unsigned long os_random(void) { return os_rand(); }
static int get_random(uint8_t *buf, size_t len)
{
    while (len) {
        uint32_t v = os_rand();
        size_t k = len < 4 ? len : 4;
        memcpy(buf, &v, k);
        buf += k;
        len -= k;
    }
    return 0;
}

static void nothing(void) {}

/* ---- the radio's clocks and resets (ESP-IDF's periph_ctrl.c and the
   S3's clk_gate_ll.h): SYSCON's Wi-Fi clock and reset registers ---- */
#define WIFI_CLK_EN     0x60026014u     /* SYSTEM_WIFI_CLK_EN_REG */
#define WIFI_RST_EN     0x60026018u     /* SYSTEM_CORE_RST_EN_REG */
#define CLK_COMMON      0x0078078Fu     /* SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M (bit 22: the PHY's calibration) */
#define CLK_PHY         0x00400000u     /* SYSTEM_WIFI_CLK_PHY_EN_M */
#define CLK_RNG         0x00008000u     /* SYSTEM_WIFI_CLK_RNG_EN */
#define RST_WIFIMAC     0x00000004u     /* SYSTEM_WIFIMAC_RST */
#define RST_BT          0x00003E08u     /* BTBB, RW_BTMAC, RW_BTLP and their registers' */

static int common_refs;

static void set_bits(uint32_t reg, uint32_t m, int on)
{
    uint32_t ps = irq_save();
    uint32_t v = readl(REG(reg));
    writel(on ? v | m : v & ~m, REG(reg));
    irq_restore(ps);
}

void wifi_common_clock(int on)          /* esp_phy_common_clock_enable/disable */
{
    if (on ? common_refs++ == 0 : --common_refs == 0)
        set_bits(WIFI_CLK_EN, CLK_COMMON, on);
}

/* phy_module_enable/disable: the PHY's calibration clock and the RNG's
   (both kept on after), the Bluetooth baseband out of reset while the
   PHY starts (the S3's radio is one, shared; the Wi-Fi module's own mask
   is empty on the S3) */
void wifi_phy_module(int on)
{
    if (on)
        set_bits(WIFI_CLK_EN, CLK_PHY | CLK_RNG, 1);
    set_bits(WIFI_RST_EN, RST_BT, !on);
}

static void wifi_reset_mac(void)        /* periph_module_reset(PERIPH_WIFI_MODULE) */
{
    set_bits(WIFI_RST_EN, RST_WIFIMAC, 1);
    set_bits(WIFI_RST_EN, RST_WIFIMAC, 0);
}

static void wifi_clock_enable(void) {}  /* (wifi_module_enable: its S3 mask is 0) */
static void wifi_clock_disable(void) {}
static void phy_enable(void) { wifi_phy_enable(); }
static void phy_disable(void) { wifi_phy_disable(); }
static int phy_update_country_info(const char *cc) { (void)cc; return ESP_OK; }

/* the eFuse MAC (ESP-IDF's MAC_FACTORY: its bytes the other way round);
   the access point's: the station's + 1 in the last byte, as ESP-IDF's
   four-address default */
int wifi_read_mac(uint8_t *mac, unsigned int type)
{
    uint32_t w0 = readl(REG(EFUSE_MAC0)), w1 = readl(REG(EFUSE_MAC1));
    uint8_t raw[6] = { (uint8_t)w0, (uint8_t)(w0 >> 8), (uint8_t)(w0 >> 16), (uint8_t)(w0 >> 24),
                       (uint8_t)w1, (uint8_t)(w1 >> 8) };
    for (int i = 0; i < 6; i++)
        mac[i] = raw[5 - i];
    if (type == 1)                      /* ESP_MAC_WIFI_SOFTAP */
        mac[5] += 1;
    else if (type != 0)                 /* (ESP_MAC_WIFI_STA) */
        return ESP_FAIL;
    return ESP_OK;
}

/* ---- timers: ESP-IDF's ETSTimer emulation's scheme, an rtos timer in
   timer_arg and a mark in timer_expire (the library owns the 20 bytes) ---- */
struct ets_timer { struct ets_timer *next; uint32_t expire, period; void (*fn)(void *); void *arg; };
#define TIMER_MARK 0x12121212u

static void timer_setfn(void *pt, void *fn, void *arg)
{
    struct ets_timer *e = pt;
    if (e->expire != TIMER_MARK) {
        memset(e, 0, sizeof *e);
        e->expire = TIMER_MARK;
    }
    if (!e->arg) {
        struct rtos_timer *t = kmalloc(sizeof *t);
        if (!t) {
            kprintf("wifi: no memory for a timer\n");
            return;
        }
        rtos_timer_init(t, (void (*)(void *))fn, arg);
        e->arg = t;
    }
}

static void timer_arm_us(void *pt, uint32_t us, _Bool repeat)
{
    struct ets_timer *e = pt;
    if (e->expire == TIMER_MARK && e->arg)
        rtos_timer_arm_us(e->arg, us, repeat);
}

static void timer_arm(void *pt, uint32_t ms, _Bool repeat) { timer_arm_us(pt, ms * 1000u, repeat); }

static void timer_disarm(void *pt)
{
    struct ets_timer *e = pt;
    if (e->expire == TIMER_MARK && e->arg)
        rtos_timer_disarm(e->arg);
}

static void timer_done(void *pt)
{
    struct ets_timer *e = pt;
    if (e->expire == TIMER_MARK) {
        if (e->arg) {
            rtos_timer_disarm(e->arg);
            kfree(e->arg);
        }
        e->arg = 0;
        e->expire = 0;
    }
}

/* ---- time ---- */
static int64_t timer_get_time(void) { return (int64_t)(clock_ns() / 1000); }

static int get_time(void *t)            /* struct os_time { long sec, usec; } */
{
    uint64_t us = clock_ns() / 1000;
    ((int32_t *)t)[0] = (int32_t)(us / 1000000);
    ((int32_t *)t)[1] = (int32_t)(us % 1000000);
    return 0;
}

static uint32_t slowclk_cal_get(void) { return readl(REG(RTC_STORE1)); }

/* ---- NVS: none (the library's init asks for none: nvs_enable 0) ---- */
static int nvs_none(void) { return ESP_ERR_NVS_NOT_INITIALIZED; }
static int nvs_get_none(void) { return ESP_ERR_NVS_NOT_FOUND; }

/* ---- the log: levels 1 error .. 5 verbose; wifi_log_level shown ---- */
static void log_writev(unsigned int level, const char *tag, const char *fmt, va_list ap)
{
    if ((int)level > wifi_log_level)
        return;
    kprintf("wifi: %s: ", tag ? tag : "?");
    kvprintf(fmt, ap);
}

static void log_write(unsigned int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_writev(level, tag, fmt, ap);
    va_end(ap);
}

static uint32_t log_timestamp(void) { return (uint32_t)(clock_ns() / 1000000); }

/* ---- coexistence: none ---- */
static int ret0(void) { return 0; }

#define F(f) ((void *)(f))
struct wifi_osi_funcs g_wifi_osi_funcs = {
    ._version = 8,                      /* ESP_WIFI_OS_ADAPTER_VERSION */
    ._env_is_chip = F(env_is_chip),
    ._set_intr = F(set_intr),
    ._clear_intr = F(clear_intr),
    ._set_isr = F(set_isr),
    ._ints_on = F(ints_on),
    ._ints_off = F(ints_off),
    ._is_from_isr = F(is_from_isr),
    ._spin_lock_create = F(spin_lock_create),
    ._spin_lock_delete = F(spin_lock_delete),
    ._wifi_int_disable = F(int_disable),
    ._wifi_int_restore = F(int_restore),
    ._task_yield_from_isr = F(yield_from_isr),
    ._semphr_create = F(semphr_create),
    ._semphr_delete = F(semphr_delete),
    ._semphr_take = F(semphr_take),
    ._semphr_give = F(semphr_give),
    ._wifi_thread_semphr_get = F(thread_semphr_get),
    ._mutex_create = F(mutex_create),
    ._recursive_mutex_create = F(mutex_create),
    ._mutex_delete = F(mutex_delete),
    ._mutex_lock = F(mutex_lock),
    ._mutex_unlock = F(mutex_unlock),
    ._queue_create = F(queue_create),
    ._queue_delete = F(queue_delete),
    ._queue_send = F(queue_send),
    ._queue_send_from_isr = F(queue_send_from_isr),
    ._queue_send_to_back = F(queue_send),
    ._queue_send_to_front = F(queue_send_front),
    ._queue_recv = F(queue_recv),
    ._queue_msg_waiting = F(queue_msg_waiting),
    ._event_group_create = F(event_group_create),
    ._event_group_delete = F(event_group_delete),
    ._event_group_set_bits = F(event_group_set_bits),
    ._event_group_clear_bits = F(event_group_clear_bits),
    ._event_group_wait_bits = F(event_group_wait_bits),
    ._task_create_pinned_to_core = F(task_create_pinned),
    ._task_create = F(task_create),
    ._task_delete = F(task_delete),
    ._task_delay = F(task_delay),
    ._task_ms_to_tick = F(task_ms_to_tick),
    ._task_get_current_task = F(task_get_current),
    ._task_get_max_priority = F(task_get_max_priority),
    ._malloc = F(os_malloc),
    ._free = F(os_free),
    ._event_post = F(event_post),
    ._get_free_heap_size = F(free_heap),
    ._rand = F(os_rand),
    ._dport_access_stall_other_cpu_start_wrap = F(nothing),
    ._dport_access_stall_other_cpu_end_wrap = F(nothing),
    ._wifi_apb80m_request = F(nothing),
    ._wifi_apb80m_release = F(nothing),
    ._phy_disable = F(phy_disable),
    ._phy_enable = F(phy_enable),
    ._phy_update_country_info = F(phy_update_country_info),
    ._read_mac = F(wifi_read_mac),
    ._timer_arm = F(timer_arm),
    ._timer_disarm = F(timer_disarm),
    ._timer_done = F(timer_done),
    ._timer_setfn = F(timer_setfn),
    ._timer_arm_us = F(timer_arm_us),
    ._wifi_reset_mac = F(wifi_reset_mac),
    ._wifi_clock_enable = F(wifi_clock_enable),
    ._wifi_clock_disable = F(wifi_clock_disable),
    ._wifi_rtc_enable_iso = F(nothing),
    ._wifi_rtc_disable_iso = F(nothing),
    ._esp_timer_get_time = F(timer_get_time),
    ._nvs_set_i8 = F(nvs_none),
    ._nvs_get_i8 = F(nvs_get_none),
    ._nvs_set_u8 = F(nvs_none),
    ._nvs_get_u8 = F(nvs_get_none),
    ._nvs_set_u16 = F(nvs_none),
    ._nvs_get_u16 = F(nvs_get_none),
    ._nvs_open = F(nvs_none),
    ._nvs_close = F(nothing),
    ._nvs_commit = F(nvs_none),
    ._nvs_set_blob = F(nvs_none),
    ._nvs_get_blob = F(nvs_get_none),
    ._nvs_erase_key = F(nvs_none),
    ._get_random = F(get_random),
    ._get_time = F(get_time),
    ._random = F(os_random),
    ._slowclk_cal_get = F(slowclk_cal_get),
    ._log_write = F(log_write),
    ._log_writev = F(log_writev),
    ._log_timestamp = F(log_timestamp),
    ._malloc_internal = F(os_malloc),
    ._realloc_internal = F(os_realloc),
    ._calloc_internal = F(os_calloc),
    ._zalloc_internal = F(os_zalloc),
    ._wifi_malloc = F(os_malloc),
    ._wifi_realloc = F(os_realloc),
    ._wifi_calloc = F(os_calloc),
    ._wifi_zalloc = F(os_zalloc),
    ._wifi_create_queue = F(wifi_create_queue),
    ._wifi_delete_queue = F(wifi_delete_queue),
    ._coex_init = F(ret0),
    ._coex_deinit = F(nothing),
    ._coex_enable = F(ret0),
    ._coex_disable = F(nothing),
    ._coex_status_get = F(ret0),
    ._coex_condition_set = F(nothing),
    ._coex_wifi_request = F(ret0),
    ._coex_wifi_release = F(ret0),
    ._coex_wifi_channel_set = F(ret0),
    ._coex_event_duration_get = F(ret0),
    ._coex_pti_get = F(ret0),
    ._coex_schm_status_bit_clear = F(nothing),
    ._coex_schm_status_bit_set = F(nothing),
    ._coex_schm_interval_set = F(ret0),
    ._coex_schm_interval_get = F(ret0),
    ._coex_schm_curr_period_get = F(ret0),
    ._coex_schm_curr_phase_get = F(ret0),
    ._coex_schm_process_restart = F(ret0),
    ._coex_schm_register_cb = F(ret0),
    ._coex_register_start_cb = F(ret0),
    ._coex_schm_flexible_period_set = F(ret0),
    ._coex_schm_flexible_period_get = F(ret0),
    ._coex_schm_get_phase_by_idx = F(ret0),
    ._magic = (int32_t)0xDEADBEAF,      /* ESP_WIFI_OS_ADAPTER_MAGIC */
};

/* ---- ktest=osi: the table called as the library calls it ----
   A task made through it; a software interrupt (CPU interrupt 7) whose
   handler, bound by _set_isr, sends to a queue from the interrupt and
   asks for a switch; the task's receive woken by it; the per-thread
   semaphore; an ETSTimer; the critical section nested; the MAC. */
#include "asm/setup.h"
#define SOFT_INT 7
#define O g_wifi_osi_funcs
typedef int32_t (*q_isr_t)(void *, void *, void *);
typedef int32_t (*q_recv_t)(void *, void *, uint32_t);
typedef void *(*mk2_t)(uint32_t, uint32_t);
typedef void *(*mk0_t)(void);
typedef int32_t (*take_t)(void *, uint32_t);
typedef int32_t (*give_t)(void *);
typedef _Bool (*isr_q_t)(void);

static void *t_q, *t_done;
static volatile int t_isr_in, t_isr_seen, t_timer_runs, t_bad;
static uint32_t t_ets[5];

#define T_CHECK(c, what)                                                    \
    do {                                                                    \
        if (!(c)) {                                                         \
            kprintf("ktest: osi: %s FAILED (line %d)\n", what, __LINE__);   \
            t_bad++;                                                        \
        }                                                                   \
    } while (0)

static void t_isr(void *arg)
{
    __asm__ volatile ("wsr.intclear %0\n\trsync" : : "a"(1u << SOFT_INT));
    uint32_t v = (uint32_t)(unsigned long)arg;
    int32_t woke = 0;
    t_isr_in = ((isr_q_t)O._is_from_isr)();
    t_isr_seen++;
    ((q_isr_t)O._queue_send_from_isr)(t_q, &v, &woke);
    if (woke)
        ((void (*)(void))O._task_yield_from_isr)();
}

static void t_tick(void *arg)
{
    (void)arg;
    t_timer_runs++;
}

static void t_task(void *arg)
{
    (void)arg;
    T_CHECK(!((isr_q_t)O._is_from_isr)(), "is_from_isr false in a task");
    ((void (*)(int32_t, void *, void *))O._set_isr)(SOFT_INT, (void *)t_isr, (void *)0x5A5Au);
    ((void (*)(uint32_t))O._ints_on)(1u << SOFT_INT);
    uint32_t got = 0;
    __asm__ volatile ("wsr.intset %0\n\trsync" : : "a"(1u << SOFT_INT));   /* (taken once the kernel idles) */
    T_CHECK(((q_recv_t)O._queue_recv)(t_q, &got, 100) == 1 && got == 0x5A5A, "a receive woken by the interrupt's send");
    T_CHECK(t_isr_seen == 1 && t_isr_in, "the handler ran once, is_from_isr true there");
    ((void (*)(uint32_t))O._ints_off)(1u << SOFT_INT);
    void *s1 = ((mk0_t)O._wifi_thread_semphr_get)(), *s2 = ((mk0_t)O._wifi_thread_semphr_get)();
    T_CHECK(s1 && s1 == s2 && ((take_t)O._semphr_take)(s1, 0) == 0, "the thread's own semaphore, made once, empty");
    void *mux = ((mk0_t)O._spin_lock_create)();
    uint32_t a = ((uint32_t (*)(void *))O._wifi_int_disable)(mux);
    uint32_t b = ((uint32_t (*)(void *))O._wifi_int_disable)(mux);
    ((void (*)(void *, uint32_t))O._wifi_int_restore)(mux, b);
    ((void (*)(void *, uint32_t))O._wifi_int_restore)(mux, a);
    uint32_t ps;
    __asm__ volatile ("rsr.ps %0" : "=a"(ps));
    T_CHECK(ps == a, "the critical section nested and given back");
    ((void (*)(void *))O._spin_lock_delete)(mux);
    ((void (*)(void *, void *, void *))O._timer_setfn)(t_ets, (void *)t_tick, 0);
    T_CHECK(t_ets[1] == TIMER_MARK && t_ets[4], "an ETSTimer set up in its own 20 bytes");
    ((void (*)(void *, uint32_t, _Bool))O._timer_arm_us)(t_ets, 15000, 1);
    ((void (*)(uint32_t))O._task_delay)(((int32_t (*)(uint32_t))O._task_ms_to_tick)(105));
    ((void (*)(void *))O._timer_disarm)(t_ets);
    int runs = t_timer_runs;
    ((void (*)(uint32_t))O._task_delay)(5);
    T_CHECK(runs >= 4 && runs <= 6 && t_timer_runs == runs, "a periodic ETSTimer (20 ms here: two ticks) then disarmed");
    ((void (*)(void *))O._timer_done)(t_ets);
    T_CHECK(t_ets[1] == 0 && t_ets[4] == 0, "the timer done");
    ((give_t)O._semphr_give)(t_done);
    ((void (*)(void *))O._task_delete)(0);       /* (never returns) */
    t_bad++;
}

static void t_main(void *arg)
{
    (void)arg;
    T_CHECK(O._version == 8 && O._magic == (int32_t)0xDEADBEAF, "the table's marks");
    T_CHECK(rtos_start() == 0, "the timer thread");
    t_q = ((mk2_t)O._queue_create)(4, 4);
    t_done = ((mk2_t)O._semphr_create)(1, 0);
    void *h = 0;
    int32_t r = ((int32_t (*)(void *, const char *, uint32_t, void *, uint32_t, void *, uint32_t))
                     O._task_create_pinned_to_core)((void *)t_task, "ktest-wifi", 6656, 0, 23, &h, 0);
    T_CHECK(r == 1 && h, "a task made");
    T_CHECK(((take_t)O._semphr_take)(t_done, 300) == 1, "the task done (3 s)");
    uint8_t m[6], ap[6];
    wifi_read_mac(m, 0);
    wifi_read_mac(ap, 1);
    T_CHECK(ap[5] == (uint8_t)(m[5] + 1) && !memcmp(m, ap, 5), "the access point's MAC: the station's + 1");
    kprintf("ktest: osi: the MAC %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    kprintf("ktest: osi %s\n", t_bad ? "FAILED" : "ok");
}

int arch_ktest(const char *name)
{
    if (strcmp(name, "wifi") == 0) {
        if (wifi_ktest() < 0)
            kprintf("ktest: wifi FAILED (no Wi-Fi libraries in this kernel: WIFI_BLOBS=)\n");
        return 1;
    }
    if (strcmp(name, "wcrypto") == 0) {
        if (wcrypto_ktest() < 0)
            kprintf("ktest: wcrypto FAILED (built with the Wi-Fi libraries only: WIFI_BLOBS=)\n");
        return 1;
    }
    if (strcmp(name, "osi") != 0)
        return 0;
    if (!kthread_create(t_main, 0, "ktest-osi", 0))
        kprintf("ktest: osi FAILED (not made)\n");
    return 1;
}
