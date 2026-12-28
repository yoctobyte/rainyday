/* Rainyday: the wall clock: read once from a PL031 (ARM's real-time clock:
   seconds since 1970), QEMU's goldfish (nanoseconds) or a Loongson LS7A's
   (a date) when the device tree has one, then kept on
   clock_ns; set there too when set here. Without one it starts at 0. The
   calendar arithmetic is Howard Hinnant's public days-from-civil algorithm,
   in both directions (as arch/xtensa/rtc.c). */
#include <stdint.h>
#include "asm/rtc.h"
#include "asm/clock.h"
#include "asm/io.h"
#include "../../mm.h"
#include "../../lib/fdt.h"
#include "common.h"

#define PL031_DR 0x00                   /* the time */
#define PL031_MR 0x04                   /* the alarm: when the time is just this */
#define PL031_LR 0x08                   /* writes set it */
#define PL031_IMSC 0x10                 /* 1: the alarm interrupts */
#define PL031_ICR 0x1C                  /* 1: seen */

static int64_t base;                    /* the epoch when clock_ns was 0 */

int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int t[3])
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    t[0] = (int)((int64_t)yoe + era * 400 + (m <= 2));
    t[1] = (int)m;
    t[2] = (int)d;
}

#define GOLDFISH_LOW  0x00              /* reading it latches the high half; written last, it sets */
#define GOLDFISH_HIGH 0x04
#define GOLDFISH_ALARM_LOW  0x08        /* written last, it sets the alarm */
#define GOLDFISH_ALARM_HIGH 0x0C
#define GOLDFISH_IRQ_ON     0x10
#define GOLDFISH_ALARM_OFF  0x14
#define GOLDFISH_IRQ_SEEN   0x1C
static int goldfish;

#define LS7A_SET0 0x24                  /* the date to set: seconds at bit 4, minutes 10, hours 16, day 21, month 26 */
#define LS7A_SET1 0x28                  /* the year less 1900 */
#define LS7A_GET0 0x2C
#define LS7A_GET1 0x30
#define LS7A_CTRL 0x40                  /* bit 8 the oscillator, 11 this clock, 13 the other counter */
static int ls7a;

/* base from the chip (0: none, as it was), or the firmware (ARCH_RTC, asm/rtc.h) */
static void rtc_read(volatile uint8_t *r)
{
#ifdef ARCH_RTC
    int64_t now = rtc_fw_get();
    if (now > 0)
        base = now - (int64_t)(clock_ns() / 1000000000u);
#endif
    if (r)
        base = -(int64_t)(clock_ns() / 1000000000u);
    if (r && ls7a) {
        writel(readl(r + LS7A_CTRL) | 1u << 8 | 1u << 11 | 1u << 13, r + LS7A_CTRL);
        uint32_t d = readl(r + LS7A_GET0), y = readl(r + LS7A_GET1);
        if (d >> 26 && (d >> 21 & 31))      /* (else never set) */
            base += days_from_civil_k(1900 + (int64_t)y, d >> 26, d >> 21 & 31) * 86400 +
                    (int64_t)((d >> 16 & 31) * 3600 + (d >> 10 & 63) * 60 + (d >> 4 & 63));
    } else if (r && goldfish) {
        uint64_t low = readl(r + GOLDFISH_LOW);
        base += (int64_t)(((uint64_t)readl(r + GOLDFISH_HIGH) << 32 | low) / 1000000000u);
    } else if (r) {
        base += (int64_t)readl(r + PL031_DR);
    }
}

#ifdef ARCH_SUSPEND
static int alarm_node = -1;             /* the chip, if it has an alarm */
#endif

static volatile uint8_t *chip(void)
{
    static volatile uint8_t *r;
    static int looked;
    uint64_t a, n;
    if (!looked++) {
#ifdef ARCH_RTC
        rtc_read(0);
        return 0;
#endif
        int node = fdt_find(0, "arm,pl031");
        if (node < 0) {
            node = fdt_find(0, "google,goldfish-rtc");
            goldfish = 1;
        }
        if (node < 0) {
            node = fdt_find(0, "loongson,ls7a-rtc");
            ls7a = 1;
        }
        if (node >= 0 && fdt_reg(node, 0, &a, &n) == 0)
            r = ioremap(a, n);
#ifdef ARCH_SUSPEND
        if (r && !ls7a)
            alarm_node = node;
#endif
        int l;
        const void *was = fdt_prop(fdt_path("/chosen"), "rainyday,epoch", &l);
        if (!r && was && l == 8)        /* (UEFI keeps the chip to itself: its time when it let go, efi_stub.c) */
            base = (int64_t)fdt_cells(was, 2);
        rtc_read(r);
    }
    return r;
}

/* the machine was off: the time from the chip again (clock_ns stood still) */
void rtc_resume(void)
{
    rtc_read(chip());
}

#ifdef ARCH_SUSPEND
/* the alarm's interrupt (looked up when asked: the controller comes after the clock) */
static int alarm_irq(void)
{
    int level;
    return chip() && alarm_node >= 0 ? fdt_irq(alarm_node, 0, &level) : -1;
}

/* how far ahead an alarm can be: nowhere without one */
uint64_t rtc_alarm_reach(void)
{
    return alarm_irq() < 0 ? 0 : 0x80000000u;
}

/* asleep until then (0: the alarm off, and seen). The interrupt it comes by, or -1 */
int rtc_wake_at(uint64_t epoch)
{
    volatile uint8_t *r = chip();
    int irq = alarm_irq();
    if (irq < 0)
        return -1;
    if (goldfish) {
        writel(0, r + GOLDFISH_IRQ_ON);
        writel(0, r + GOLDFISH_ALARM_OFF);
        writel(0, r + GOLDFISH_IRQ_SEEN);
        if (epoch) {
            uint64_t ns = epoch * 1000000000u;
            writel(1, r + GOLDFISH_IRQ_ON);
            writel((uint32_t)(ns >> 32), r + GOLDFISH_ALARM_HIGH);
            writel((uint32_t)ns, r + GOLDFISH_ALARM_LOW);
        }
        return irq;
    }
    writel(0, r + PL031_IMSC);
    writel(1, r + PL031_ICR);
    if (epoch) {
        uint32_t now = readl(r + PL031_DR);
        if ((int32_t)((uint32_t)epoch - now) < 2)
            epoch = now + 2;            /* (it only comes at that very second: never one gone by) */
        writel((uint32_t)epoch, r + PL031_MR);
        writel(1, r + PL031_IMSC);
    }
    return irq;
}
#endif

uint64_t rtc_epoch(void)
{
    chip();
    return (uint64_t)(base + (int64_t)(clock_ns() / 1000000000u));
}

void rtc_get(int t[6])
{
    int64_t e = (int64_t)rtc_epoch();
    int64_t days = e / 86400, s = e % 86400;
    civil_from_days(days, t);
    t[3] = (int)(s / 3600);
    t[4] = (int)(s / 60 % 60);
    t[5] = (int)(s % 60);
}

void rtc_set(const int t[6])
{
    int64_t e = days_from_civil_k(t[0], (unsigned)t[1], (unsigned)t[2]) * 86400 +
                t[3] * 3600 + t[4] * 60 + t[5];
    base = e - (int64_t)(clock_ns() / 1000000000u);
    volatile uint8_t *r = chip();
#ifdef ARCH_RTC
    base = e - (int64_t)(clock_ns() / 1000000000u);     /* (chip() may have read it only now) */
    rtc_fw_set(t);
#endif
    if (r && ls7a) {
        writel((uint32_t)(t[0] - 1900), r + LS7A_SET1);
        writel((uint32_t)(t[1] << 26 | t[2] << 21 | t[3] << 16 | t[4] << 10 | t[5] << 4), r + LS7A_SET0);
    } else if (r && goldfish) {
        uint64_t ns = (uint64_t)e * 1000000000u;
        writel((uint32_t)(ns >> 32), r + GOLDFISH_HIGH);
        writel((uint32_t)ns, r + GOLDFISH_LOW);
    } else if (r) {
        writel((uint32_t)e, r + PL031_LR);
    }
}
