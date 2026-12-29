/* Rainyday aarch64: the generic timer: the virtual counter (CNTVCT_EL0) at
   the rate CNTFRQ_EL0 says, and each CPU's virtual timer, or
   the physical one where the machine was entered at EL2. The tick over it
   is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "../../lib/fdt.h"
#include "arm64.h"

uint64_t cycles(void)
{
    isb();                              /* (not read ahead of what came before) */
    return read_sysreg(cntvct_el0);
}

void arch_init_clock(void)
{
    uint32_t said = fdt_u32(fdt_find(0, "arm,armv8-timer"), "clock-frequency", 0);  /* (firmware that left CNTFRQ unset) */
    clock_start(said ? said : read_sysreg(cntfrq_el0), "the generic timer");
}

void timer_set(uint64_t at)
{
    if (boot_el2) {                     /* (the virtual one is a guest's: kvm.c. Its offset is 0 outside of one) */
        write_sysreg(at, cntp_cval_el0);
        write_sysreg(1, cntp_ctl_el0);
    } else {
        write_sysreg(at, cntv_cval_el0);
        write_sysreg(1, cntv_ctl_el0);  /* on, not masked */
    }
    isb();
}

void timer_cpu_setup(void)
{
    static int irq = -1;
    if (irq < 0) {
        /* the tree's interrupts: secure, non-secure, virtual, hypervisor */
        int level;
        irq = fdt_irq(fdt_find(0, "arm,armv8-timer"), boot_el2 ? 1 : 2, &level);
        if (irq < 0)
            irq = boot_el2 ? 30 : 27;   /* (PPIs 14 and 11, what the base architecture recommends) */
        irq_percpu(irq, timer_irq);
    }
    irq_percpu_on(irq);
}
