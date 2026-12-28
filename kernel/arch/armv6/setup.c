/* Rainyday armv6: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../mm.h"
#include "../../lib/fdt.h"
#include "../arm/arm.h"
#include "bcm2835.h"
#include "vfp11.h"
#include "../../lib/string.h"

volatile uint8_t *pci_io;               /* (no PCI, no I/O ports) */

void semihost_exit(uint32_t status);

/* no counter runs that early: the device tree's bytes, where a Raspberry
   Pi's firmware puts a random seed (/chosen's rng-seed) and the board's
   serial number (boot.S mapped its first 2 MiB) */
uint64_t boot_noise(void)
{
    const uint32_t *p = P2V(boot_dtb & ~3ULL);
    uint32_t n = __builtin_bswap32(p[1]) / 4;   /* (the header's total size) */
    uint64_t h = 0xCBF29CE484222325ULL;
    for (uint32_t i = 0; i < n && i < 1 << 19; i++)
        h = (h ^ p[i]) * 0x100000001B3ULL;
    return h;
}

void machine_halt(int code)
{
    semihost_exit((uint32_t)(uint8_t)code << 1 | 1);    /* (as arm's: QEMU's tests) */
    if (code == 0x10) {
        bcm2835_reset(1);
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    bcm2835_reset(0);
}

void machine_stop_others(void) { }

int arch_ktest(const char *name)
{
    if (strcmp(name, "vfp11") != 0)
        return 0;
    kprintf("ktest: vfp11 %s\n", vfp11_ktest() ? "ok" : "FAILED (an instruction the unit left over is not finished as it should)");
    return 1;
}

void arch_init_early(void)
{
    cpus[0].online = 1;
    int l;
    const char *model = fdt_prop(0, "model", &l);
    kprintf("rainyday: %s; device tree: %u bytes\n", model ? model : "an unnamed machine", fdt_size());
    cpu_init();
    boot_screen();
}

int arch_param(const char *w)
{
    (void)w;
    return 0;
}

void arch_init_devices(void)
{
    kprintf("rainyday: programs' memory shut to the kernel (domains)\n");
    if (bcm2835_irq_init() < 0) {
        kprintf("rainyday: no interrupt controller this knows (a BCM2835's)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    timer_cpu_init();
    kuser_init();
}
