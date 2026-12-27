/* Rainyday mips: hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). The machine is turned off by its south bridge, other CPUs by
   the power controller (smp.c).

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image. No tables are needed
   for it: it runs in KSEG0, where the kernel is too. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../common/common.h"
#include "mips.h"

void tlb_empty(void);                   /* boot.S */
void malta_off(void);
void malta_irq_off(void);

extern char hib_stub[], hib_stub_end[];

void hib_cpu_keep(struct hib_cpu *c) 
{
    c->status = read_c0(12, 0);
    c->cycles = cycles();
}

void hib_cpu_set(const struct hib_cpu *c)
{
    caches_all();                       /* (code came back as data) */
    vm_switch(vm_kernel_pml4());        /* (state_back's vm_switch then does load the kept one's) */
    tlb_empty();
    write_c0(c->status, 12, 0);
    if (cpu_index() == 0) {             /* Count started again: on from where it stood (the others then ask this CPU) */
        write_c0((uint32_t)c->cycles, 9, 0);
        cycles_from(c->cycles);
    }
}

void hib_cpu_start(void) { secondary_setup(); }

int hib_firmware(void) { return fdt_find(0, "intel,i8259") >= 0; }      /* (a Malta, and so its south bridge) */
void hib_power_off(void) { malta_off(); }

int hib_irqs_suspend(void)
{
    malta_irq_off();
    return 0;
}

void hib_irqs_resume(void) { malta_irq_init(); }

/* ---- the last step ---- */

static uint32_t stub;

int arch_hib_prepare(void)
{
    uint64_t pa = frame_alloc();
    if (!pa)
        return -1;
    stub = (uint32_t)(unsigned long)P2V(pa);
    memcpy(P2V(pa), hib_stub, (size_t)(hib_stub_end - hib_stub));
    sync_code(pa, PAGE_SIZE);
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    register uint32_t a0 __asm__("$4") = (uint32_t)(unsigned long)list, a1 __asm__("$5") = (uint32_t)hib_stack(0);
    register uint32_t a2 __asm__("$6") = (uint32_t)(unsigned long)hib_wake;
    __asm__ volatile ("jr %0" : : "r"(stub), "r"(a0), "r"(a1), "r"(a2) : "memory");
    __builtin_unreachable();
}
