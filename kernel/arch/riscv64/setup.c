/* Rainyday riscv64: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "riscv.h"

volatile uint8_t *pci_io;               /* PCI's I/O ports (asm/io.h); 0: none */
extern uint64_t boot_hart;              /* boot.S */

/* QEMU's exit (its virt machine's test device) */
static volatile uint8_t *exit_reg;

void machine_halt(int code)
{
    /* the status isa-debug-exit gives on a PC, so that the same scripts serve */
    if (exit_reg) {
        writel((uint32_t)(uint8_t)code << 17 | 1u << 16 | 0x3333, exit_reg);
        for (volatile int i = 0; i < 50000000; i++)     /* (it goes when it gets to it; asked by the SBI too */
            ;                                           /* meanwhile, now and then with status 0) */
    }
    if (code == 0x10) {
        sbi(SBI_SRST, 0, 0, 0, 0, 0);   /* shut down */
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    sbi(SBI_SRST, 0, 1, 0, 0, 0);       /* cold */
}

void machine_stop_others(void)
{
    smp_stop_others();
}

void arch_init_early(void)
{
    cpus[0].online = 1;
    cpus[0].hart = boot_hart;
    int l;
    const char *model = fdt_prop(0, "model", &l);
    kprintf("rainyday: %s; device tree: %u bytes\n", model ? model : "an unnamed machine", fdt_size());
    isa_init();
    cpu_init();
    boot_screen();
    uint64_t a, n;
    int t = fdt_find(0, "sifive,test1");
    if (t >= 0 && fdt_reg(t, 0, &a, &n) == 0)
        exit_reg = ioremap(a, n);
}

int arch_param(const char *w)
{
    (void)w;
    return 0;
}

void arch_init_devices(void)
{
    if (plic_init() < 0) {
        kprintf("rainyday: no interrupt controller this knows (a PLIC)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    timer_cpu_init();
    smp_start();                        /* the other CPUs: idle until there is work */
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
