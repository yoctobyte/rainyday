/* Rainyday aarch64: hibernation (tickets 0067, 0167; the image itself:
   hibimage.c). Nothing but the memory comes through, so what this machine
   holds elsewhere is kept there first and set up again after: each CPU's
   registers, the interrupt controller's lines and message tables, the
   timers and the clock (on from where it stood), the serial ports, PCI's
   configuration space. The call runs on the boot CPU (power.c moves it).

   The other CPUs all end up waiting for the big lock, which this one holds
   (smp.c's leave looks at smp_parking there): each keeps its context and
   turns itself off (PSCI). Afterwards they are started as at boot and go
   back into that wait.

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, by tables outside it
   too: a copy of the direct map in TTBR1, all of it writable, and the stub's
   own page at its physical address in TTBR0. Then it loads the image's
   tables (at the same place, as it is the same kernel) and enters hib_wake.
   Needs PSCI: to turn the CPUs off, and the machine. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/fpu.h"
#include "asm/clock.h"
#include "asm/hib.h"
#include "../../proc.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../console.h"
#include "../../kprintf.h"
#include "../../errno.h"
#include "../../dev/pci.h"
#include "../../dev/virtio.h"
#include "../../lib/string.h"
#include "../../lib/fdt.h"
#include "../../multiboot.h"
#include "arm64.h"
#include "pt.h"

extern char _start[], __data_start[], _end[];
extern uint64_t secondary_stack;        /* boot.S's secondary_start takes it */
extern char secondary_start[];

/* ---- hibstub.S ---- */
struct ctx { uint64_t x19_x30[12], sp; };
int suspend_save(struct ctx *c);        /* 0; and again, by suspend_jump: 1 */
void suspend_jump(struct ctx *c) __attribute__((noreturn));
extern char hib_stub[], hib_stub_end[];

/* a CPU's state besides its general registers; the rest is set as at boot */
static struct cpu_state {
    struct ctx ctx;
    uint64_t cr3, tls, sp_el0, mdscr;
    int parked;
} state[MAXCPU];
static uint8_t wake_stack[MAXCPU][8192] __attribute__((aligned(16)));

static void state_keep(struct cpu_state *s)
{
    if (current)
        fpu_save(current->arch.fp);
    s->cr3 = this_cpu->cr3;
    s->tls = read_sysreg(tpidr_el0);
    s->sp_el0 = read_sysreg(sp_el0);
    s->mdscr = read_sysreg(mdscr_el1);
}

/* on a CPU as boot.S leaves it: back into its suspend_save */
static void __attribute__((noreturn)) state_back(struct cpu_state *s)
{
    cpu_init();
    vm_leave_idmap();
    vm_switch(s->cr3);
    write_sysreg(s->tls, tpidr_el0);
    write_sysreg(s->sp_el0, sp_el0);
    write_sysreg(s->mdscr, mdscr_el1);
    isb();
    suspend_jump(&s->ctx);
}

/* ---- the other CPUs ---- */

volatile int smp_parking;

void smp_park_here(void)
{
    struct cpu_state *s = &state[cpu_index()];
    state_keep(s);
    if (suspend_save(&s->ctx) == 0) {
        this_cpu->online = 0;           /* (no message waits on it now) */
        dsb_sy();
        __atomic_store_n(&s->parked, 1, __ATOMIC_SEQ_CST);
        psci(PSCI_CPU_OFF, 0, 0, 0);
        for (;;)                        /* (it could not: park_others sees that) */
            __asm__ volatile ("wfi");
    }
    if (current)
        fpu_restore(current->arch.fp);
}

/* secondary_main: a parked CPU, started again */
void smp_unparked(void)
{
    struct cpu_state *s = &state[cpu_index()];
    if (!s->parked)
        return;
    cpu_init();                         /* (state_back does these two again: harmless) */
    vm_leave_idmap();
    gic_cpu_init();
    timer_cpu_init();
    s->parked = 0;
    __atomic_store_n(&this_cpu->online, 1, __ATOMIC_SEQ_CST);
    state_back(s);
}

static int is_off(int cpu)
{
    return state[cpu].parked && psci(PSCI_AFFINITY_INFO, cpus[cpu].mpidr, 0, 0) == 1;
}

/* all of them off, or -EBUSY (those that are stay so until wake_others) */
static int park_others(void)
{
    int me = cpu_index(), left = 0;
    for (int i = 0; i < MAXCPU; i++)
        state[i].parked = 0;
    __atomic_store_n(&smp_parking, 1, __ATOMIC_SEQ_CST);
    int was[MAXCPU];
    for (int i = 0; i < MAXCPU; i++)
        if ((was[i] = i != me && cpus[i].online))
            ipi_send(i, IPI_RESCHED);
    uint64_t until = clock_ns() + 1000000000ULL;
    do {
        left = 0;
        for (int i = 0; i < MAXCPU; i++)
            left += was[i] && !is_off(i);
    } while (left && clock_ns() < until);
    __atomic_store_n(&smp_parking, 0, __ATOMIC_SEQ_CST);
    if (left)
        kprintf("rainyday: hibernation: %d of %d other CPUs did not turn off\n", left, ncpu - 1);
    return left ? -EBUSY : 0;
}

static void wake_others(void)
{
    for (int i = 0; i < MAXCPU; i++) {
        if (!state[i].parked)
            continue;
        secondary_stack = (uint64_t)(wake_stack[i] + sizeof wake_stack[i]);
        dsb_sy();
        uint64_t until = clock_ns() + 1000000000ULL;
        long r;
        do                              /* (one on its way off still is on) */
            r = psci(PSCI_CPU_ON, cpus[i].mpidr, image_phys(secondary_start), (uint64_t)i);
        while (r != 0 && clock_ns() < until);
        while (r == 0 && !__atomic_load_n(&cpus[i].online, __ATOMIC_SEQ_CST) && clock_ns() < until)
            __asm__ volatile ("yield");
        if (!cpus[i].online)
            kprintf("rainyday: hibernation: CPU %d did not come back (PSCI: %ld)\n", i, r);
    }
}

/* ---- the image written ---- */

int arch_suspend_cpu(void)
{
    return cpu_index();
}

int arch_can_hibernate(void)
{
    return psci(PSCI_FEATURES, PSCI_SYSTEM_OFF, 0, 0) >= 0 && psci(PSCI_FEATURES, PSCI_CPU_OFF, 0, 0) >= 0 &&
           !virtio_mmio_driven();       /* (their drivers have no way back yet) */
}

void arch_hib_mark(void)
{
    /* the code and constants (the data has changed already: boot.S), and
       where the loader put them and the device tree */
    hib_sum_add(_start, (uint64_t)(__data_start - _start));
    hib_sum_add(&kernel_delta, sizeof kernel_delta);
    hib_sum_add(&boot_dtb, sizeof boot_dtb);
}

/* what dtb.c takes out of boot.mmap and the kernel uses */
int arch_hib_region(int i, uint64_t *lo, uint64_t *hi)
{
    if (i == 0) {
        *lo = image_phys(_start), *hi = image_phys(_end);
        return 1;
    }
    if (i == 1) {
        *lo = PAGE_ROUND_DOWN(boot_dtb), *hi = PAGE_ROUND_UP(boot_dtb + fdt_size());
        return 1;
    }
    if (i == 2 && boot_beside.keep_hi > boot_beside.keep_lo) {
        *lo = PAGE_ROUND_DOWN(boot_beside.keep_lo), *hi = PAGE_ROUND_UP(boot_beside.keep_hi);
        return 1;
    }
    return 0;
}

int arch_hibernate(struct blkdev *d)
{
    if (cpu_index() != 0)
        return -EAGAIN;
    if (park_others() < 0) {
        wake_others();
        return -EBUSY;
    }
    uint64_t ns = clock_ns();
    struct proc *me = current;
    state_keep(&state[0]);
    pci_suspend_all();
    int r = gic_suspend(), quiet = r == 0;
    hib_skip_make();                    /* (before the save: the image's side frees it) */
    if (!quiet) {
        kprintf("rainyday: hibernation: this interrupt controller cannot be stopped\n");
        r = -ENODEV;
    } else if (suspend_save(&state[0].ctx) == 0) {
        this_cpu->cur = 0;              /* (its disk polled: nothing may sleep here) */
        r = hib_write(d);
        this_cpu->cur = me;
        if (r == 0) {
            kprintf("rainyday: the image is written; power off\n");
            psci(PSCI_SYSTEM_OFF, 0, 0, 0);
            r = -EIO;                   /* (it is still on) */
        }
    } else {
        this_cpu->cur = me;
        pmm_rebuild(0);                 /* (its free frames hold the booting kernel's leavings) */
    }
    clock_resume(ns);
    serial_resume();
    gic_resume();
    timer_cpu_init();
    rtc_resume();
    pci_resume_all();
    wake_others();
    if (me)
        fpu_restore(me->arch.fp);
    return r;
}

/* ---- and taken back ---- */

/* where hib_stub goes: the image's boot CPU, the MMU on by the image's
   tables, on wake_stack[0] */
static void hib_wake(void)
{
    state_back(&state[0]);
}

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
    pci_pm_suspend();
    if (park_others() < 0)
        kprintf("rainyday: resume: the other CPUs not all off (going on)\n");
    pci_dma_off_all();
    if (gic_suspend() < 0)
        kprintf("rainyday: resume: the interrupt controller not stopped (going on)\n");
    vm_switch(vm_kernel_pml4());        /* (no program's tables; nothing of TTBR0 left in the TLB) */
    __asm__ volatile ("dsb ishst\n\ttlbi vmalle1is\n\tdsb ish\n\tisb" : : : "memory");
    write_sysreg(stub_ttbr0, ttbr0_el1);
    isb();
    void (*go)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))stub_pa;
    go((uint64_t)list, stub_ttbr1, stub_empty, image_phys(boot_pgd), (uint64_t)(wake_stack[0] + sizeof wake_stack[0]),
       (uint64_t)hib_wake);
    for (;;)                            /* (it does not return) */
        __asm__ volatile ("wfi");
}
