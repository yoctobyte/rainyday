/* Rainyday x86-64: AMD's chipset watchdog (the SB800 and FCH "TCO" timer,
   Linux's drivers/watchdog/sp5100_tco.c), so a hung kernel resets the
   machine by itself (a box netbooted and tested unattended reboots into
   its next run). The kernel pets it from a thread of its own: while the
   scheduler runs, the thread runs; a kernel stuck with the big lock, its
   interrupts off, or halted by a panic stops petting, and the timer
   resets the machine after its timeout.

   The chipsets: the SMBus function 1022:780B (Hudson-2) and 1022:790B
   (FCH, "KERNCZ"), and ATI's 1002:4385 from revision 0x40 (SB800). Layout
   by revision as Linux has it: Hudson-2 from 0x41 and FCH from 0x49 use
   the EFCH registers, the others the SB800's; FCH from 0x59 (Zen) keeps
   its power-management registers in MMIO only and is not done here, nor
   the SP5100 itself (4385 before 0x40: its registers in PCI space).
   Power-management registers through the index/data ports 0xCD6/0xCD7.
   The timer: two 32-bit registers in MMIO, control (bit 0 run, 1 fired,
   2 action: 0 reset, 3 disabled, 7 trigger) and count (in seconds once
   the resolution is set so).

   watchdog=0 on the command line leaves it off; watchdog=N, N seconds
   (10..600; default 60). Stopped across suspend and hibernation (its
   PCI function's pm hooks) and at halt or power off. */
#include <stdint.h>
#include "asm/io.h"
#include "../../dev/pci.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../proc.h"
#include "../../lib/string.h"
#include "sp5100_tco.h"
#include "itco.h"

#define PM_INDEX 0xCD6
#define PM_DATA 0xCD7

#define WDT_RUN (1u << 0)
#define WDT_FIRED (1u << 1)
#define WDT_ACTION_OFF (1u << 2)        /* (set: power off; clear: reset) */
#define WDT_DISABLED (1u << 3)
#define WDT_TRIGGER (1u << 7)

/* SB800's power-management registers */
#define SB800_ACPI_MMIO_EN 0x24         /* dword: the ACPI MMIO block, bit 0 decode */
#define SB800_WDT_BASE 0x48             /* dword: the timer's address, bit 0 decode */
#define SB800_WDT_CONFIG 0x4C           /* bits 1:0: resolution (3: 1 s) */
#define SB800_WDT_CONTROL 0x48          /* byte: bit 0 decode, bit 1 disable */
/* EFCH's */
#define EFCH_DECODEEN 0x00              /* bit 7: the timer at 0xFEB00000 */
#define EFCH_ISACONTROL 0x04            /* bit 1: the ACPI MMIO block at 0xFED80000 */
#define EFCH_DECODEEN3 0x03             /* bits 1:0 resolution (3: 1 s), 3:2 disable */
#define EFCH_WDT_ADDR 0xFEB00000u
#define ACPI_MMIO_WDT 0xB00             /* the timer in the ACPI MMIO block */

static int opt_seconds = 60;
static volatile uint32_t *wdt;          /* control, then count */
static int running;
static int efch;
static uint64_t pet_chan;

int sp5100_tco_param(const char *v)
{
    int n = 0;
    if (!*v)
        return -1;
    for (; *v >= '0' && *v <= '9' && n < 100000; v++)
        n = n * 10 + (*v - '0');
    if (*v || (n && (n < 10 || n > 600)))
        return -1;
    opt_seconds = n;
    return 0;
}

static uint8_t pm_read8(uint8_t reg)
{
    outb(PM_INDEX, reg);
    return inb(PM_DATA);
}

static void pm_update8(uint8_t reg, uint8_t keep, uint8_t set)
{
    outb(PM_INDEX, reg);
    uint8_t v = inb(PM_DATA);
    outb(PM_DATA, (uint8_t)((v & keep) | set));
}

static uint32_t pm_read32(uint8_t reg)
{
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--)
        v = v << 8 | pm_read8((uint8_t)(reg + i));
    return v;
}

/* the timer's registers: where the chipset decodes them, or turned on at
   the usual place (0: none) */
static uint64_t find_timer(void)
{
    if (efch) {
        if (pm_read8(EFCH_DECODEEN) & 0x80)
            return EFCH_WDT_ADDR;
        if (pm_read8(EFCH_ISACONTROL) & 0x02)
            return 0xFED80000u + ACPI_MMIO_WDT;
        pm_update8(EFCH_DECODEEN, 0xFF, 0x80);  /* (as Linux: decode it at 0xFEB00000) */
        return pm_read8(EFCH_DECODEEN) & 0x80 ? EFCH_WDT_ADDR : 0;
    }
    uint32_t a = pm_read32(SB800_WDT_BASE);
    if (a & 1)
        return a & ~7u;
    uint32_t m = pm_read32(SB800_ACPI_MMIO_EN);
    if ((m & 3) == 1)                   /* (decoded, and in memory space, not I/O) */
        return (m & ~0xFFFu) + ACPI_MMIO_WDT;
    return 0;
}

/* resolution 1 s, the timer decoded and not disabled */
static void enable(void)
{
    if (efch)
        pm_update8(EFCH_DECODEEN3, (uint8_t)~0x0C, 0x03);
    else {
        pm_update8(SB800_WDT_CONFIG, 0xFF, 0x03);
        pm_update8(SB800_WDT_CONTROL, (uint8_t)~0x02, 0x01);
    }
}

/* enabled; the count, reset as the action, running */
static void start(void)
{
    enable();
    wdt[1] = (uint32_t)opt_seconds;
    uint32_t c = wdt[0] & ~WDT_ACTION_OFF;
    wdt[0] = c | WDT_RUN;
    wdt[0] = c | WDT_RUN | WDT_TRIGGER;
    running = 1;
}

static void stop(void)
{
    if (!wdt)
        return;
    running = 0;
    wdt[0] &= ~WDT_RUN;
}

int arch_watchdog_running(void)
{
    return (wdt && running) || itco_running();      /* (AMD's, or Intel's: itco.c) */
}

int sp5100_tco_seconds(void)
{
    return opt_seconds;
}

void sp5100_tco_stop(void)
{
    stop();
}

static void pm_suspend_hook(void *a)
{
    (void)a;
    stop();
}

static void pm_resume_hook(void *a)
{
    (void)a;
    start();                            /* (the firmware's resume may have reset it: set up again) */
}

static void petter(void *a)
{
    (void)a;
    for (;;) {
        if (running)
            wdt[0] |= WDT_TRIGGER;      /* (the count starts again from the top) */
        sleep_nointr_until(&pet_chan, ticks + (uint64_t)(opt_seconds / 6 > 1 ? opt_seconds / 6 : 1) * HZ);
    }
}

void sp5100_tco_init(void)
{
    struct pci_dev d;
    int layout = -1;
    if (pci_find(0x1022, 0x780B, &d) == 0) {
        uint8_t rev = (uint8_t)pci_read32(&d, 0x08);
        layout = rev >= 0x41;
    } else if (pci_find(0x1022, 0x790B, &d) == 0) {
        uint8_t rev = (uint8_t)pci_read32(&d, 0x08);
        if (rev >= 0x59) {
            kprintf("sp5100_tco: FCH revision %#x (Zen): its registers are MMIO-only, not done\n", rev);
            return;
        }
        layout = rev >= 0x49;
    } else if (pci_find(0x1002, 0x4385, &d) == 0) {
        uint8_t rev = (uint8_t)pci_read32(&d, 0x08);
        if (rev < 0x40) {
            kprintf("sp5100_tco: SP5100 (revision %#x): not done\n", rev);
            return;
        }
        layout = 0;
    }
    if (layout < 0)
        return;
    if (!opt_seconds) {
        kprintf("sp5100_tco: off (watchdog=0)\n");
        return;
    }
    efch = layout;
    uint64_t pa = find_timer();
    if (!pa) {
        kprintf("sp5100_tco: the timer's registers are not decoded: none\n");
        return;
    }
    wdt = ioremap(pa, 8);
    if (!wdt)
        return;
    enable();
    uint32_t c = wdt[0];
    if (c == 0xFFFFFFFFu || (c & WDT_DISABLED)) {
        kprintf("sp5100_tco: disabled in hardware (control %#x at %#llx)\n", c, (unsigned long long)pa);
        wdt = 0;
        return;
    }
    if (c & WDT_FIRED) {
        kprintf("sp5100_tco: the last boot ended by this watchdog\n");
        wdt[0] = c | WDT_FIRED;         /* (write 1 to clear) */
    }
    start();
    pci_claim(&d, "sp5100_tco");
    pci_set_pm(&d, pm_suspend_hook, pm_resume_hook, 0);
    kthread_create(petter, 0, "watchdog", 50);
    kprintf("sp5100_tco: %s at %#llx, %d s, petted by the kernel\n", efch ? "EFCH" : "SB800",
            (unsigned long long)pa, opt_seconds);
}
