/* Rainyday aarch64: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "arm64.h"

volatile uint8_t *pci_io;               /* PCI's I/O ports (asm/io.h); 0: none */

long psci_hvc(uint32_t fn, uint64_t a, uint64_t b, uint64_t c);        /* entry.S */
long psci_smc(uint32_t fn, uint64_t a, uint64_t b, uint64_t c);
void semihost_exit(uint64_t status);
int cpu_param(const char *w);           /* cpu.c */

/* the firmware's power interface (ARM DEN 0022), by the call the device tree names */
static int how = -1;                    /* 0 none, 1 hvc, 2 smc */
int psci_is_hvc(void) { return how == 1; }      /* (psci() was called) */

long psci(uint32_t fn, uint64_t a, uint64_t b, uint64_t c)
{
    if (how < 0) {
        int n = fdt_find(0, "arm,psci-1.0"), l;
        if (n < 0)
            n = fdt_find(0, "arm,psci-0.2");
        const char *m = fdt_prop(n, "method", &l);
        how = !m ? 0 : strcmp(m, "hvc") == 0 ? 1 : strcmp(m, "smc") == 0 ? 2 : 0;
    }
    return how == 1 ? (long)(int32_t)psci_hvc(fn, a, b, c) : how == 2 ? (long)(int32_t)psci_smc(fn, a, b, c) : -1;
}

void machine_halt(int code)
{
    /* QEMU with -semihosting (the tests'): exits, with the status its
       isa-debug-exit gives on a PC, so that the same scripts serve */
    semihost_exit((uint64_t)(uint8_t)code << 1 | 1);
    if (code == 0x10) {
        psci(PSCI_SYSTEM_OFF, 0, 0, 0);
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    psci(PSCI_SYSTEM_RESET, 0, 0, 0);
}

void machine_stop_others(void)
{
    smp_stop_others();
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
    return cpu_param(w);
}

void arch_init_devices(void)
{
    kprintf("rainyday: PAN %s, PXN on\n", cpu_has_pan ? "on" : "off");
    if (gic_init() < 0) {
        kprintf("rainyday: no interrupt controller this knows (GIC version 2 or 3)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    gpio_keys_init();
    timer_cpu_init();
    smp_start();                        /* the other CPUs: idle until there is work */
    cpu_flaws_say();
    virtio_mmio_scan();
}

int arch_ktest(const char *name)
{
    if (strcmp(name, "imagewx") != 0)
        return 0;
    kprintf("ktest: imagewx %s\n", vm_image_wx_ok() ? "ok"
            : "FAILED (the kernel's code is writable, or its data or the direct map could be run)");
    return 1;
}
