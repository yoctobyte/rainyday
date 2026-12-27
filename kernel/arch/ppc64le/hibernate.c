/* Rainyday ppc64le: hibernation's own part (the rest:
   arch/common/hibernate.c, hibimage.c). A CPU is turned off and on by RTAS.

   The kernel is always at the same place, and a CPU needs no page tables to
   reach it: the next boot copies the last pages over with translation off,
   from the code it is (hib_stub), and is the image's kernel then. What the
   hypervisor was told (where the process table is, the bridge's DMA table,
   interrupts little-endian) the booting kernel told it alike. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "ppc64.h"

extern char secondary_start[];          /* boot.S */
void hib_stub(struct hib_node *list, uint64_t stack, void (*to)(void), uint64_t tlb_sets) __attribute__((noreturn));   /* hibstub.S */
void hib_stop_self(void *args, uint64_t entry, uint64_t base) __attribute__((noreturn));

void hib_cpu_keep(struct hib_cpu *c) { (void)c; }

void hib_cpu_start(void)
{
    cpu_init();
    mmu_cpu_init();                     /* (its TLB forgotten too) */
    xics_cpu_init();
}

void hib_cpu_set(const struct hib_cpu *c)
{
    (void)c;
    hib_cpu_start();
}

/* (not by rtas_call: that is for one CPU at a time, and this one does not have
   the lock. All that do this write the same words, and none reads an answer) */
void hib_cpu_off(void)
{
    static uint32_t args[16] __attribute__((aligned(64)));
    args[0] = __builtin_bswap32((uint32_t)rtas_token("stop-self"));
    args[1] = 0;
    args[2] = __builtin_bswap32(1);
    hcall(H_CPPR, 0, 0, 0, 0, 0);       /* (no interrupt for it) */
    hib_stop_self(args, rtas_entry, rtas_base);
}

int hib_cpu_is_off(int cpu)
{
    uint32_t state;                     /* 0 stopped, 1 on its way, 2 not */
    return rtas_call(rtas_token("query-cpu-stopped-state"), 1, 2, &state, (uint32_t)cpus[cpu].id) == 0 && state == 0;
}

long hib_cpu_on(int cpu)
{
    return rtas_call(rtas_token("start-cpu"), 3, 1, 0, (uint32_t)cpus[cpu].id, (uint32_t)image_phys(secondary_start), (uint32_t)cpu);
}

int hib_firmware(void)
{
    return rtas_token("stop-self") != -1 && rtas_token("query-cpu-stopped-state") != -1 && rtas_token("start-cpu") != -1 &&
           rtas_token("power-off") != -1;
}

void hib_power_off(void)
{
    rtas_call(rtas_token("power-off"), 2, 1, 0, 0xFFFFFFFFu, 0xFFFFFFFFu);
    for (uint64_t until = clock_ns() + 2000000000ULL; clock_ns() < until; )
        cpu_relax();
}

int hib_irqs_suspend(void)
{
    xics_suspend();
    return 0;
}

void hib_irqs_resume(void) { xics_resume(); }
void hib_pci_resumed(void) { xics_msi_resume(); }

int arch_hib_prepare(void) { return 0; }

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    vm_switch(vm_kernel_pml4());
    hib_stub(list, hib_stack(0), hib_wake, cpu_isa31 ? 1 : 128);
}
