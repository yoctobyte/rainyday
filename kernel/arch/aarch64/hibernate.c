/* Rainyday aarch64: hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). The CPUs are turned off and on by PSCI, as is the machine.

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, by tables outside it
   too: a copy of the direct map in TTBR1, all of it writable, and the stub's
   own page at its physical address in TTBR0. Then it loads the image's
   tables (at the same place, as it is the same kernel) and enters hib_wake. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../dev/iommu.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/string.h"
#include "arm64.h"
#include "pt.h"
#include "kvm_hyp.h"

extern char secondary_start[], hib_stub[], hib_stub_end[];      /* boot.S, hibstub.S */

void hib_cpu_keep(struct hib_cpu *c)
{
    c->tls = read_sysreg(tpidr_el0);
    c->sp_el0 = read_sysreg(sp_el0);
    c->mdscr = read_sysreg(mdscr_el1);
}

void hib_cpu_set(const struct hib_cpu *c)
{
    cpu_init();
    vm_leave_idmap();
    write_sysreg(c->tls, tpidr_el0);
    write_sysreg(c->sp_el0, sp_el0);
    write_sysreg(c->mdscr, mdscr_el1);
    isb();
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

int hib_cpu_is_off(int cpu) { return psci(PSCI_AFFINITY_INFO, cpus[cpu].mpidr, 0, 0) == 1; }

long hib_cpu_on(int cpu)
{
    dsb_sy();
    return psci(PSCI_CPU_ON, cpus[cpu].mpidr, image_phys(secondary_start), (uint64_t)cpu);
}

int hib_firmware(void)
{
    return psci(PSCI_FEATURES, PSCI_SYSTEM_OFF, 0, 0) >= 0 && psci(PSCI_FEATURES, PSCI_CPU_OFF, 0, 0) >= 0;
}

void hib_power_off(void) { psci(PSCI_SYSTEM_OFF, 0, 0, 0); }

int hib_irqs_suspend(void)
{
    iommu_shutdown();                   /* (no device's DMA any more) */
    if (gic_suspend() == 0)
        return 0;
    iommu_resume();
    return -1;
}
void hib_irqs_resume(void)
{
    gic_resume();
    iommu_resume();
}

int hib_can_suspend(void) { return psci(PSCI_FEATURES, PSCI_SYSTEM_SUSPEND, 0, 0) >= 0; }
void hib_irqs_wake(const int *irq, int n) { gic_wake(irq, n); }

long hib_suspend(void)
{
    dsb_sy();
    return psci(PSCI_SYSTEM_SUSPEND, image_phys(secondary_start), 0, 0);
}

/* ---- the last step ---- */

static uint64_t stub_pa, stub_ttbr0, stub_ttbr1, stub_empty;

/* a copy of these tables, writable throughout; 0: no memory */
static uint64_t copy_map(const uint64_t *t, int shift)
{
    uint64_t pa = frame_alloc(), *to = P2V(pa);
    if (!pa)
        return 0;
    for (int i = 0; i < 512; i++) {
        if (shift > 12 && pt_is_table(t[i])) {
            uint64_t n = copy_map(P2V(D_ADDR(t[i])), shift - 9);
            if (!n)
                return 0;
            to[i] = pt_table(n);
        } else {
            to[i] = t[i] & ~D_RO;
        }
    }
    return pa;
}

int arch_hib_prepare(void)
{
    uint64_t t[4];
    for (int i = 0; i < 4; i++) {
        if (!(t[i] = frame_alloc()))
            return -1;
        memset(P2V(t[i]), 0, PAGE_SIZE);
    }
    if (!(stub_pa = frame_alloc()) || !(stub_empty = frame_alloc()) || !(stub_ttbr1 = frame_alloc()))
        return -1;
    memset(P2V(stub_empty), 0, PAGE_SIZE);
    memset(P2V(stub_ttbr1), 0, PAGE_SIZE);
    for (int i = 0; i < 4; i++)         /* the stub's page, where it is */
        ((uint64_t *)P2V(t[i]))[stub_pa >> (39 - 9 * i) & 511] = i < 3 ? pt_table(t[i + 1]) : pt_leaf(stub_pa, 0, 0);
    stub_ttbr0 = t[0];
    /* the direct map: the slots from its own up to kmalloc's */
    for (uint64_t i = DIRECT_MAP >> 39 & 511; i < (VMALLOC_BASE >> 39 & 511); i++)
        if (pt_is_table(boot_pgd[i])) {
            uint64_t n = copy_map(P2V(D_ADDR(boot_pgd[i])), 30);
            if (!n)
                return -1;
            ((uint64_t *)P2V(stub_ttbr1))[i] = pt_table(n);
        }
    memcpy(P2V(stub_pa), hib_stub, (size_t)(hib_stub_end - hib_stub));
    sync_code(stub_pa, PAGE_SIZE);
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    if (boot_el2)
        hyp_call_el1(HYP_OFF, 0, 0, 0);         /* (its tables may lie where the image goes; kvm.c starts it again) */
    vm_switch(vm_kernel_pml4());        /* (no program's tables; nothing of TTBR0 left in the TLB) */
    __asm__ volatile ("dsb ishst\n\ttlbi vmalle1is\n\tdsb ish\n\tisb" : : : "memory");
    write_sysreg(stub_ttbr0, ttbr0_el1);
    isb();
    void (*go)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))stub_pa;
    go((uint64_t)list, stub_ttbr1, stub_empty, image_phys(boot_pgd), hib_stack(0), (uint64_t)hib_wake);
    for (;;)                            /* (it does not return) */
        __asm__ volatile ("wfi");
}
