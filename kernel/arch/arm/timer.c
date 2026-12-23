/* Rainyday arm: the generic timer: the virtual counter (CNTVCT) at
   the rate CNTFRQ says, and each CPU's virtual timer. The tick over it
   is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "../../lib/fdt.h"
#include "arm.h"

uint64_t cycles(void)
{
    isb();                              /* (not read ahead of what came before) */
    return read_cp64(1, c14);
}

void arch_init_clock(void)
{
    uint32_t said = fdt_u32(fdt_find(0, "arm,armv7-timer"), "clock-frequency", 0);  /* (firmware that left CNTFRQ unset) */
    clock_start(said ? said : read_cp(0, c14, c0, 0), "the generic timer");
}

void timer_set(uint64_t at)
{
    write_cp64(at, 3, c14);            /* CNTV_CVAL */
    write_cp(1, 0, c14, c3, 1);         /* CNTV_CTL: on, not masked */
    isb();
}

void timer_cpu_setup(void)
{
    static int irq = -1;
    if (irq < 0) {
        /* the tree's interrupts: secure, non-secure, virtual, hypervisor */
        int level;
        irq = fdt_irq(fdt_find(0, "arm,armv7-timer"), 2, &level);
        if (irq < 0)
            irq = 27;                   /* (PPI 11, what the base architecture recommends) */
        irq_percpu(irq, timer_irq);
    }
    irq_percpu_on(irq);
}
