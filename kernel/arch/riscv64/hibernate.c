/* Rainyday riscv64: hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). The CPUs are turned off and on by the firmware (SBI HSM), as
   is the machine (SRST).

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, with paging off; it
   gets there by tables that have the kernel's half and that page at its
   physical address. Then it loads the image's tables.

   The firmware boots on whichever hart comes first, so this may not be the
   one that was the image's CPU 0, which the interrupts go to: that one is
   started then, and takes over; this one turns itself off, and is started
   with the others. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/string.h"
#include "riscv.h"
#include "pt.h"

extern char secondary_start[], hib_stub[], hib_stub_end[], hib_woken[];         /* boot.S, hibstub.S */
extern uint64_t secondary_stack;

#define HART_START  0
#define HART_STOP   1
#define HART_STATUS 2                   /* 0 started, 1 stopped, 2 and 3 on the way */

void hib_cpu_keep(struct hib_cpu *c) { (void)c; }
void hib_cpu_set(const struct hib_cpu *c) { (void)c; cpu_init(); }
void hib_cpu_start(void) { cpu_init(); }

void hib_cpu_off(void)
{
    csr_write(sie, 0);
    fence();
    sbi(SBI_HSM, HART_STOP, 0, 0, 0, 0);
}

int hib_cpu_is_off(int cpu) { return sbi_value(SBI_HSM, HART_STATUS, (reg_t)cpus[cpu].hart) == 1; }

long hib_cpu_on(int cpu)
{
    fence();
    return sbi(SBI_HSM, HART_START, (reg_t)cpus[cpu].hart, (reg_t)image_phys(secondary_start), (reg_t)cpu, 0);
}

int hib_firmware(void)
{
    return sbi_value(SBI_BASE, 3, SBI_HSM) > 0 && sbi_value(SBI_BASE, 3, SBI_SRST) > 0;         /* (probe_extension) */
}

void hib_power_off(void) { sbi(SBI_SRST, 0, 0, 0, 0, 0); }

int hib_irqs_suspend(void)
{
    plic_suspend();
    return 0;
}

void hib_irqs_resume(void) { plic_resume(); }

/* ---- the last step ---- */

static uint8_t landing[4096] __attribute__((aligned(16)));      /* a stack, till it is known who goes on */

/* hib_woken: the image's memory, by its tables, on this hart */
void hib_landed(uint64_t hart);
void hib_landed(uint64_t hart)
{
    if (hart != cpus[0].hart) {
        secondary_stack = hib_stack(0);
        while (hib_cpu_on(0) != 0)      /* (secondary_main: smp_unparked; it was turned off, or never on) */
            ;
        for (;;)
            hib_cpu_off();
    }
    __asm__ volatile ("mv sp, %0\n\tcall hib_wake" : : "r"(hib_stack(0)) : "memory");
    __builtin_unreachable();
}

static uint64_t stub_pa, stub_root;

int arch_hib_prepare(void)
{
    uint64_t t[2];
    if (!(stub_pa = frame_alloc()) || !(stub_root = frame_alloc()) || !(t[0] = frame_alloc()) || !(t[1] = frame_alloc()))
        return -1;
    uint64_t *root = P2V(stub_root);
    memset(P2V(t[0]), 0, PAGE_SIZE);
    memset(P2V(t[1]), 0, PAGE_SIZE);
    for (int i = 0; i < 512; i++)
        root[i] = i < PT_USER_SLOTS ? 0 : boot_pgd[i];
    /* the stub's page, where it is (RAM ends within the lower half) */
    root[stub_pa >> 30 & 511] = pt_table(t[0]);
    ((uint64_t *)P2V(t[0]))[stub_pa >> 21 & 511] = pt_table(t[1]);
    ((uint64_t *)P2V(t[1]))[stub_pa >> 12 & 511] = pt_leaf(stub_pa, 0, 0);
    memcpy(P2V(stub_pa), hib_stub, (size_t)(hib_stub_end - hib_stub));
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    uint64_t hart = cpus[0].hart;
    hib_quiet();
    csr_write(sie, 0);
    csr_write(satp, SATP_MODE | stub_root >> 12);
    sfence_all();
    __asm__ volatile ("fence.i" : : : "memory");
    void (*go)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))stub_pa;
    go((uint64_t)list, (uint64_t)P2V(0), SATP_MODE | image_phys(boot_pgd) >> 12, (uint64_t)hib_woken,
       (uint64_t)(landing + sizeof landing), hart);
    for (;;)                            /* (it does not return) */
        cpu_halt();
}
