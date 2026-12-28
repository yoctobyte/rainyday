/* Rainyday: hibernation for the arches of arch/common/common.h (tickets
   0067, 0167; the image itself: hibimage.c; asm/hib.h and the arch's
   hibernate.c: the CPU's registers, how one is turned off and on, the last
   step). Nothing but the memory comes through, so what the machine holds
   elsewhere is kept there first and set up again after: each CPU's
   registers, the interrupt controller's lines and message tables, the
   timers and the clock (on from where it stood), the serial ports, PCI's
   configuration space. The call runs on CPU 0 (power.c moves it).

   The other CPUs all end up waiting for the big lock, which this one holds
   (smp.c's leave looks at smp_parking there): each keeps its context and
   turns itself off. Afterwards they are started as at boot and go back into
   that wait. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/thread.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/hib.h"
#include "../../proc.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../console.h"
#include "../../kprintf.h"
#include "../../errno.h"
#include "../../dev/pci.h"
#include "../../power.h"
#include "../../dev/rtc.h"
#include "../../lib/fdt.h"
#include "../../multiboot.h"
#include "common.h"

extern char _start[], __data_start[], _end[];
extern uint64_t secondary_stack;        /* boot.S's secondary_start takes it */

static struct cpu_state {
    struct hib_cpu cpu;
    uint64_t cr3;
    int parked;
} state[MAXCPU];
static uint8_t wake_stack[MAXCPU][8192] __attribute__((aligned(16)));

static void state_keep(struct cpu_state *s)
{
    if (current)
        arch_switch_out(current);
    s->cr3 = this_cpu->cr3;
    hib_cpu_keep(&s->cpu);
}

/* on a CPU as boot.S leaves it: back into its suspend_save */
static void __attribute__((noreturn)) state_back(struct cpu_state *s)
{
    hib_cpu_set(&s->cpu);
    vm_switch(s->cr3);
    suspend_jump(&s->cpu.ctx);
}

uint64_t hib_stack(int cpu) { return (uint64_t)(unsigned long)(wake_stack[cpu] + sizeof wake_stack[cpu]); }

void hib_wake(void) { state_back(&state[0]); }

/* ---- the other CPUs ---- */

volatile int smp_parking;

void smp_park_here(void)
{
    struct cpu_state *s = &state[cpu_index()];
    state_keep(s);
    if (suspend_save(&s->cpu.ctx) == 0) {
        this_cpu->online = 0;           /* (no message waits on it now) */
        __atomic_store_n(&s->parked, 1, __ATOMIC_SEQ_CST);
        hib_cpu_off();
        for (;;)                        /* (it could not: park_others sees that) */
            cpu_halt();
    }
    timer_cpu_init();                   /* (last: hib_cpu_set sets the interrupts it takes as at boot) */
    if (current)
        arch_switch_in(current);
}

/* secondary_main: a parked CPU, started again */
void smp_unparked(void)
{
    struct cpu_state *s = &state[cpu_index()];
    if (cpu_index() == 0)               /* (riscv64: the image came back on another CPU than its own first) */
        hib_wake();
    if (!s->parked)
        return;
    hib_cpu_start();
    s->parked = 0;
    __atomic_store_n(&this_cpu->online, 1, __ATOMIC_SEQ_CST);
    state_back(s);
}

static int is_off(int cpu)
{
    return state[cpu].parked && hib_cpu_is_off(cpu);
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
        secondary_stack = hib_stack(i);
        uint64_t until = clock_ns() + 1000000000ULL;
        long r;
        do                              /* (one on its way off still is on) */
            r = hib_cpu_on(i);
        while (r != 0 && clock_ns() < until);
        until = clock_ns() + 1000000000ULL;     /* (starting it may have taken long: mips) */
        while (r == 0 && !__atomic_load_n(&cpus[i].online, __ATOMIC_SEQ_CST) && clock_ns() < until)
            cpu_relax();
        if (!cpus[i].online)
            kprintf("rainyday: hibernation: CPU %d did not come back (the firmware: %ld)\n", i, r);
    }
}

/* ---- the image written ---- */

int arch_suspend_cpu(void)
{
    return cpu_index();
}

int arch_can_hibernate(void)
{
    return hib_firmware();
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
        if (*lo >= boot_beside.keep_lo && *hi <= boot_beside.keep_hi)
            *hi = *lo;                  /* (in the next one: none) */
        return 1;
    }
    if (i == 2 && boot_beside.keep_hi > boot_beside.keep_lo) {
        *lo = PAGE_ROUND_DOWN(boot_beside.keep_lo), *hi = PAGE_ROUND_UP(boot_beside.keep_hi);
        return 1;
    }
    return 0;
}

/* all that would be lost kept, and quiet: -errno, or 0 and since when (up() either way
   but for -EAGAIN and -EBUSY) */
static int down(uint64_t *ns)
{
    if (cpu_index() != 0)
        return -EAGAIN;
    if (park_others() < 0) {
        wake_others();
        return -EBUSY;
    }
    *ns = clock_ns();
    state_keep(&state[0]);
    pci_suspend_all();
    if (hib_irqs_suspend() < 0) {
        kprintf("rainyday: sleep: this interrupt controller cannot be stopped\n");
        return -ENODEV;
    }
    return 0;
}

/* and set up again; r: 0, the machine was off (else it never went) */
static void up(int r, uint64_t ns)
{
    if (r == 0)
        clock_resume(ns);               /* (else it never stood still) */
    serial_resume();
    gpio_keys_resume();
    hib_irqs_resume();
    timer_cpu_init();
    wake_others();
    rtc_resume();
    pci_resume_all();
    hib_pci_resumed();
    if (current)
        arch_switch_in(current);
}

int arch_hibernate(struct blkdev *d)
{
    uint64_t ns;
    struct proc *me = current;
    int r = down(&ns);
    if (r == -EAGAIN || r == -EBUSY)
        return r;
    hib_skip_make();                    /* (before the save: the image's side frees it) */
    if (r < 0) {
        ;                               /* (as it was) */
    } else if (suspend_save(&state[0].cpu.ctx) == 0) {
        this_cpu->cur = 0;              /* (its disk polled: nothing may sleep here) */
        r = hib_write(d);
        this_cpu->cur = me;
        if (r == 0) {
            kprintf("rainyday: the image is written; power off\n");
            hib_power_off();
            r = -EIO;                   /* (it is still on) */
        }
    } else {
        this_cpu->cur = me;
        pmm_rebuild(0);                 /* (its free frames hold the booting kernel's leavings) */
    }
    up(r, ns);
    return r;
}

#ifdef ARCH_SUSPEND
/* ---- suspend to RAM ----
   The memory stays, all else goes as above; the firmware starts this CPU
   again at secondary_start, as if it had been one of the others, and
   smp_unparked leads back here. What wakes the machine is an interrupt left
   on: the clock's alarm, a key, a serial port. (Or what the firmware has of its own, as a button.) */

#define NWAKE 16

int arch_can_suspend(void)
{
    return hib_firmware() && hib_can_suspend();
}

int arch_suspend(void)
{
    uint64_t ns, at = rtc_wake_time();
    int r = down(&ns);
    if (r == -EAGAIN || r == -EBUSY)
        return r;
    if (r == 0) {
        int irq[NWAKE], n = 0;
        irq[0] = rtc_wake_at(at);
        n += at && irq[0] >= 0;
        n += gpio_keys_wake(irq + n, NWAKE - n);
        n += serial_wake(irq + n, NWAKE - n);
        hib_irqs_wake(irq, n);
        if (!n)
            kprintf("rainyday: no alarm is set: a button of the machine's wakes it, if it has one\n");
        if (suspend_save(&state[0].cpu.ctx) == 0) {
            secondary_stack = hib_stack(0);
            long e = hib_suspend();     /* (returns: it did not go) */
            kprintf("rainyday: suspend: the firmware says %ld\n", e);
            r = -EIO;
        }
        rtc_wake_at(0);
    }
    up(r, ns);
    return r;
}
#endif

/* ---- and taken back ---- */

void hib_quiet(void)
{
    pm_devices_suspend(0);
    if (park_others() < 0)
        kprintf("rainyday: resume: the other CPUs not all off (going on)\n");
    pci_dma_off_all();
    if (hib_irqs_suspend() < 0)
        kprintf("rainyday: resume: the interrupt controller not stopped (going on)\n");
}
