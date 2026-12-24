/* Rainyday ppc64le: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/fdt.h"
#include "ppc64.h"

volatile uint8_t *pci_io;               /* PCI's I/O ports (asm/io.h); 0: none */

void boot_tables(void)
{
    /* the interrupts' code, in memory the kernel cannot write (pt.h) */
    boot_beside.keep_lo = 0;
    boot_beside.keep_hi = 2UL << 20;
}

void machine_halt(int code)
{
    if (code == 0x10) {                 /* shut down (after a panic the machine stays, to be read) */
        rtas_call(rtas_token("power-off"), 2, 1, 0, 0xFFFFFFFFu, 0xFFFFFFFFu);
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    rtas_call(rtas_token("system-reboot"), 0, 1, 0);
}

void machine_stop_others(void)
{
    smp_stop_others();
}

void arch_init_early(void)
{
    int l;
    cpus[0].online = 1;
    int me = -1;
    for (int n = fdt_next(0); n >= 0 && me < 0; n = fdt_next(n)) {      /* (the first CPU in the tree is the one that boots) */
        const uint8_t *ids = fdt_prop(n, "ibm,ppc-interrupt-server#s", &l);
        if (ids && l >= 4)
            me = (int)fdt_cells(ids, 1);
    }
    cpus[0].id = me < 0 ? 0 : (uint64_t)me;
    const char *model = fdt_prop(0, "model", &l);
    kprintf("rainyday: %s; device tree: %u bytes; RTAS: %llu bytes\n", model ? model : "an unnamed machine", fdt_size(),
            (unsigned long long)rtas_size);
    cpuinfo_init();
    cpu_init();
    boot_screen();
}

int arch_param(const char *w)
{
    return cpu_flaws_param(w);
}

void arch_init_devices(void)
{
    if (xics_init() < 0) {
        kprintf("rainyday: no interrupt controller (RTAS: ibm,set-xive)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    timer_cpu_init();
    cpu_flaws_init();
    smp_start();                        /* the other CPUs: idle until there is work */
}
