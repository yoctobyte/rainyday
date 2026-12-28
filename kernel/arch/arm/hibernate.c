/* Rainyday arm (ARMv7): hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). The CPUs are turned off and on by PSCI, as is the machine.

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, by tables outside it
   too: in TTBR1 the direct map, all of it writable, and in TTBR0 the stub's
   page, at an address of a program's (RAM's own may be in the upper half,
   which TTBR0 does not have). Then it loads the image's tables (at the same
   place, as it is the same kernel) and enters hib_wake. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/string.h"
#include "arm.h"
#include "pt.h"

#define STUB_VA 0x10000

extern char secondary_start[], hib_stub[], hib_stub_end[];      /* boot.S, hibstub.S */

void hib_cpu_keep(struct hib_cpu *c) { (void)c; }

void hib_cpu_set(const struct hib_cpu *c)
{
    (void)c;
    cpu_init();
    vm_leave_idmap();
}

void hib_cpu_start(void)
{
    cpu_init();                         /* (hib_cpu_set does these two again: harmless) */
    vm_leave_idmap();
    gic_cpu_init();
}

void hib_cpu_off(void)
{
    dsb_sy();
    psci(PSCI_CPU_OFF, 0, 0, 0);
}

int hib_cpu_is_off(int cpu) { return psci(PSCI_AFFINITY_INFO, (uint32_t)cpus[cpu].mpidr, 0, 0) == 1; }

long hib_cpu_on(int cpu)
{
    dsb_sy();
    return psci(PSCI_CPU_ON, (uint32_t)cpus[cpu].mpidr, (uint32_t)image_phys(secondary_start), (uint32_t)cpu);
}

int hib_firmware(void)
{
    return psci(PSCI_FEATURES, PSCI_SYSTEM_OFF, 0, 0) >= 0 && psci(PSCI_FEATURES, PSCI_CPU_OFF, 0, 0) >= 0;
}

void hib_power_off(void) { psci(PSCI_SYSTEM_OFF, 0, 0, 0); }

int hib_irqs_suspend(void) { return gic_suspend(); }
void hib_irqs_resume(void) { gic_resume(); }

int hib_can_suspend(void) { return psci(PSCI_FEATURES, PSCI_SYSTEM_SUSPEND, 0, 0) >= 0; }
void hib_irqs_wake(const int *irq, int n) { gic_wake(irq, n); }

long hib_suspend(void)
{
    dsb_sy();
    return psci(PSCI_SYSTEM_SUSPEND, (uint32_t)image_phys(secondary_start), 0, 0);
}

/* ---- the last step ---- */

static uint64_t stub_ttbr0, stub_ttbr1, stub_empty;

static uint64_t zeroed(void)            /* a frame, or 0 */
{
    uint64_t pa = frame_alloc();
    if (pa)
        memset(P2V(pa), 0, PAGE_SIZE);
    return pa;
}

int arch_hib_prepare(void)
{
    uint64_t stub = zeroed(), low[3], high[2];
    for (int i = 0; i < 3; i++)
        if (!(low[i] = zeroed()))
            return -1;
    for (int i = 0; i < 2; i++)
        if (!(high[i] = zeroed()))
            return -1;
    if (!stub || !(stub_empty = zeroed()) || !(stub_ttbr1 = zeroed()))
        return -1;
    stub_ttbr0 = low[0];
    ((uint64_t *)P2V(low[0]))[0] = pt_table(low[1]);
    ((uint64_t *)P2V(low[1]))[0] = pt_table(low[2]);
    ((uint64_t *)P2V(low[2]))[STUB_VA >> 12] = pt_leaf(stub, 0, 0);
    /* the direct map's pieces of 2 MiB, where there are any (split ones, whole again) */
    for (uint32_t i = 0; i < DIRECT_MAP_SIZE >> 21; i++)
        if (pt_there(boot_pmds[i]))
            ((uint64_t *)P2V(high[i / 512]))[i % 512] = pt_leaf(RAM_BASE + ((uint64_t)i << 21), PTE_W | PTE_NX | PTE_PS, 0);
    for (int i = 0; i < 2; i++)
        ((uint64_t *)P2V(stub_ttbr1))[2 + i] = pt_table(high[i]);
    memcpy(P2V(stub), hib_stub, (size_t)(hib_stub_end - hib_stub));
    sync_code(stub, PAGE_SIZE);
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    vm_switch(vm_kernel_pml4());        /* (no program's tables, and nothing of them in the TLB:) */
    tlb_all();
    write_cp64(stub_ttbr0, 0, c2);
    isb();
    /* (TTBR1's: the entries 2 and 3 of a table, pt.h; all below 4 GiB. No
       stack from here on: it may be in what is not mapped any more) */
    register uint32_t r0 __asm__("r0") = (uint32_t)(unsigned long)list, r1 __asm__("r1") = (uint32_t)stub_ttbr1 + 16;
    register uint32_t r2 __asm__("r2") = (uint32_t)stub_empty + 16, r3 __asm__("r3") = (uint32_t)image_phys(boot_pgd) + 16;
    register uint32_t r4 __asm__("r4") = (uint32_t)hib_stack(0), r5 __asm__("r5") = (uint32_t)(unsigned long)hib_wake;
    __asm__ volatile ("bx %0" : : "r"(STUB_VA), "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    __builtin_unreachable();
}
