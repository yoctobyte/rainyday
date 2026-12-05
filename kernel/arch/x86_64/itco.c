/* Rainyday x86-64: Intel's chipset watchdog, the TCO timer of the LPC
   bridge, version 2 (Linux's drivers/watchdog/iTCO_wdt.c with lpc_ich.c),
   so a hung kernel resets the machine by itself, as sp5100_tco.c does on
   AMD's: a kernel thread pets it; a kernel stuck with the big lock, its
   interrupts off, or halted by a panic stops petting, and the timer resets
   the machine.

   The chipsets (TCO v2): ICH9 (QEMU's q35 too), Cougar Point and Panther
   Point (6 and 7 series), Lynx Point and Wildcat Point (8 and 9 series),
   their -LP variants (the NUC5's 9cc3). Not: ICH before 9 (other ids, not
   tried), and from Sunrise Point (100 series) on, v3 behind the SMBus and
   PMC, not done.
   Where things are:
     LPC config 0x40  ACPI base (PMBASE), I/O; TCO base = PMBASE + 0x60
     LPC config 0xF0  RCBA (bit 0 enable), its GCS at +0x3410: bit 5
                      NO_REBOOT (set: a timeout does not reset): cleared
     PMBASE + 0x30    SMI_EN: bit 13 TCO_EN (a first timeout as an SMI
                      for the firmware): cleared, as Linux does by default
     TCO + 0x00       TCO_RLD: any write reloads the count
     TCO + 0x04       TCO1_STS: bit 3 TIMEOUT (write 1 to clear)
     TCO + 0x06       TCO2_STS: bit 1 SECOND_TO (the last reset was ours)
     TCO + 0x08       TCO1_CNT: bit 11 TCO_TMR_HLT (set: halted)
     TCO + 0x12       TCO_TMR: 10 bits, in 0.6 s ticks (4..1023)
   A first timeout sets TIMEOUT and counts again; a second one with
   TIMEOUT still set resets: watchdog=N resets after N to 2N seconds of
   no petting (Linux counts it so too).

   watchdog=0 leaves it off, watchdog=N as for sp5100_tco (10..600, default
   60). Stopped at halt and power off, and across suspend. */
#include <stdint.h>
#include "asm/io.h"
#include "../../dev/pci.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../proc.h"
#include "../../lib/string.h"
#include "itco.h"

#define TCO_RLD   0x00
#define TCO1_STS  0x04
#define TCO2_STS  0x06
#define TCO1_CNT  0x08
#define TCO_TMR   0x12
#define STS_TIMEOUT   (1u << 3)
#define STS2_SECOND_TO (1u << 1)
#define CNT_TMR_HLT   (1u << 11)
#define SMI_EN    0x30
#define SMI_TCO_EN (1u << 13)
#define GCS_OFF   0x3410
#define GCS_NO_REBOOT (1u << 5)

static uint16_t tco;                    /* the TCO registers' I/O base (0: none) */
static int seconds = 60;
static int running;
static uint64_t pet_chan;

/* the TCO v2 LPC bridges, by device id range */
static const struct { uint16_t lo, hi; const char *name; } bridges[] = {
    { 0x2910, 0x291f, "ICH9" },
    { 0x1c41, 0x1c5f, "Cougar Point" },
    { 0x1e41, 0x1e5f, "Panther Point" },
    { 0x8c41, 0x8c5f, "Lynx Point" },
    { 0x9c41, 0x9c47, "Lynx Point-LP" },
    { 0x8cc1, 0x8cc6, "Wildcat Point" },
    { 0x9cc1, 0x9cc9, "Wildcat Point-LP" },
};

void itco_set_seconds(int s)
{
    seconds = s;
}

static void reload(void)
{
    outw((uint16_t)(tco + TCO_RLD), 1);
}

static void start(void)
{
    uint16_t ticks06 = (uint16_t)(seconds * 10 / 6);
    if (ticks06 < 4)
        ticks06 = 4;
    if (ticks06 > 0x3FF)
        ticks06 = 0x3FF;
    outw((uint16_t)(tco + TCO_TMR), (uint16_t)((inw((uint16_t)(tco + TCO_TMR)) & ~0x3FFu) | ticks06));
    outw((uint16_t)(tco + TCO1_STS), STS_TIMEOUT);      /* (write 1 to clear) */
    reload();
    outw((uint16_t)(tco + TCO1_CNT), (uint16_t)(inw((uint16_t)(tco + TCO1_CNT)) & ~CNT_TMR_HLT));
    running = 1;
}

static void stop(void)
{
    if (!tco)
        return;
    running = 0;
    outw((uint16_t)(tco + TCO1_CNT), (uint16_t)(inw((uint16_t)(tco + TCO1_CNT)) | CNT_TMR_HLT));
}

void itco_stop(void)
{
    stop();
}

int itco_running(void)
{
    return tco && running;
}

static void pm_suspend_hook(void *a)
{
    (void)a;
    stop();
}

static void pm_resume_hook(void *a)
{
    (void)a;
    start();
}

static void petter(void *a)
{
    (void)a;
    for (;;) {
        if (running) {
            outw((uint16_t)(tco + TCO1_STS), STS_TIMEOUT);  /* (a first timeout forgiven) */
            reload();
        }
        sleep_nointr_until(&pet_chan, ticks + (uint64_t)(seconds / 6 > 1 ? seconds / 6 : 1) * HZ);
    }
}

void itco_init(void)
{
    struct pci_dev d;
    const char *name = 0;
    for (unsigned i = 0; i < sizeof bridges / sizeof bridges[0] && !name; i++)
        for (unsigned id = bridges[i].lo; id <= bridges[i].hi && !name; id++)
            if (pci_find(0x8086, (uint16_t)id, &d) == 0)
                name = bridges[i].name;
    if (!name)
        return;
    if (!seconds) {
        kprintf("itco: off (watchdog=0)\n");
        return;
    }
    uint32_t pmbase = pci_read32(&d, 0x40) & 0xFF80u;
    uint32_t rcba = pci_read32(&d, 0xF0);
    if (!pmbase || !(rcba & 1)) {
        kprintf("itco: %s: no ACPI base (%#x) or RCBA (%#x): none\n", name, pmbase, rcba);
        return;
    }
    volatile uint32_t *gcs = ioremap((rcba & ~0x3FFFu) + GCS_OFF, 4);
    if (!gcs)
        return;
    if (*gcs & GCS_NO_REBOOT) {
        *gcs &= ~GCS_NO_REBOOT;
        if (*gcs & GCS_NO_REBOOT) {
            kprintf("itco: %s: the firmware keeps NO_REBOOT set: a timeout would not reset; off\n", name);
            return;
        }
    }
    uint32_t smi = inl((uint16_t)(pmbase + SMI_EN));
    if (smi & SMI_TCO_EN)
        outl((uint16_t)(pmbase + SMI_EN), smi & ~SMI_TCO_EN);   /* (the timeout ours, not the firmware's SMI) */
    tco = (uint16_t)(pmbase + 0x60);
    if (inw((uint16_t)(tco + TCO2_STS)) & STS2_SECOND_TO) {
        kprintf("itco: the last boot ended by this watchdog\n");
        outw((uint16_t)(tco + TCO2_STS), STS2_SECOND_TO);
    }
    start();
    pci_claim(&d, "itco");
    pci_set_pm(&d, pm_suspend_hook, pm_resume_hook, 0);
    kthread_create(petter, 0, "watchdog", 50);
    kprintf("itco: %s (8086:%04x), TCO at %#x, %d s, petted by the kernel\n", name, d.device, tco, seconds);
}
