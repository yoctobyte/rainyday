/* Rainyday Xtensa (ESP32-S3): starting and stopping the machine, as kmain
   asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "asm/clock.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "wifi_osi.h"

void clock_init(void);                  /* clock.c */
void tick_start(void);
void irq_init(void);                    /* irq.c */
void openeth_init(void);                /* openeth.c: QEMU's Ethernet */

#define RTC_OPTIONS0    0x60008000u     /* RTC_CNTL_OPTIONS0: SW_SYS_RST is bit 31 */
#define SW_SYS_RST      (1u << 31)

extern volatile uint64_t ticks;

void machine_halt(int code)
{
    kprintf("rainyday: halted (%#x) after %llu ms, %llu ticks\n", code, clock_ns() / 1000000, ticks);
    cpu_halt();
    for (;;)
        ;
}

void machine_restart(void)
{
    writel(readl(REG(RTC_OPTIONS0)) | SW_SYS_RST, REG(RTC_OPTIONS0));
}

void machine_stop_others(void)
{
    /* (the second core is not started) */
}

void psram_init(void);

void arch_init_early(void)
{
    cpus[0].online = 1;
    psram_init();
}

void arch_init_clock(void)
{
    clock_init();
}

long arch_probe(int kind, uint64_t va)
{
    (void)kind;                         /* (no MMU, no IST, no protector here) */
    (void)va;
    return -19;                         /* -ENODEV: no SMEP, no SMAP here */
}

int arch_param(const char *w)
{
    if (memcmp(w, "wifi.ssid=", 10) == 0 || memcmp(w, "wifi.psk=", 9) == 0) {
        if (wifi_param(w + 5) < 0)
            kprintf("rainyday: cannot use '%s' (an SSID 1..32 bytes, a passphrase 8..64; Wi-Fi in this kernel: "
                    "WIFI_BLOBS=)\n", w);
        return 1;
    }
    return 0;
}

void arch_init_devices(void)
{
    irq_init();
    tick_start();
    openeth_init();
}

void arch_start_threads(void)
{
    rainyday_wlan_start();              /* (wifi.ssid=: wlan0) */
}
