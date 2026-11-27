/* Rainyday x86-64: suspend to RAM (ACPI S3, ticket 0067). The machine
   loses everything but its memory: the CPU's registers and every device's
   (QEMU resets the machine on wake, as a PC's firmware does). So before:
   the I/O APIC's entries, every PCI function's configuration and the ACPI
   event enables kept, the CPU's context saved where suspend_save returns,
   the trampoline at 0x7000 set to come back here (the firmware's waking
   vector); after: the trampoline's long mode, then the boot CPU's state
   (CR4, GDT and TSS, IDT, the syscall MSRs, XCR0, CR3, FS and GS), back
   into suspend_save; then the PICs, the APICs and the timer, the clock
   (from where it stood), the serial ports and the keyboard, PCI, and
   ACPI's _WAK. The other CPUs: parked first, each by an NMI (a CPU
   waiting for the big lock has interrupts off), its context saved in the
   handler, its caches written back, halted; after the wake each is started
   again as at boot (INIT, SIPI) into s3_ap_wake, which sets it up as it
   was and returns from that NMI: whatever it was doing goes on. The call
   runs on the boot CPU (power.c moves it there): the one the firmware
   wakes. The IOMMU (vtd.c): set up again from its tables, before the
   interrupt sources. Not yet (refused, said why): a device a driver holds
   (none has a resume yet). */
#include <stdint.h>
#include "apic.h"
#include "irq.h"
#include "tsc.h"
#include "x86.h"
#include "screen.h"
#include "asm/smp.h"
#include "asm/fpu.h"
#include "asm/cpu.h"
#include "asm/io.h"
#include "asm/setup.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../lib/string.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../dev/pci.h"
#include "../../dev/iommu.h"
#include "../../acpi/acpi.h"

#define WAKE_VECTOR 0x7000              /* the trampoline (smp.c's TRAMP) */
#define MSR_FS_BASE 0xC0000100
#define MSR_GS_BASE 0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102

struct ctx { uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip; };
int suspend_save(struct ctx *c);
void suspend_jump(struct ctx *c) __attribute__((noreturn));

static struct ctx ctx;
/* the other CPUs, parked: each's context, page tables, FS and GS */
static struct ctx apctx[MAXCPU];
static uint64_t ap_cr3[MAXCPU], ap_fs[MAXCPU], ap_gs[MAXCPU], ap_kgs[MAXCPU];
static uint8_t ap_stack[MAXCPU][4096] __attribute__((aligned(16)));
volatile int smp_parking;
static volatile int nparked, ap_waking = -1;
static uint64_t kept_cr3, kept_cr4, kept_fs, kept_gs, kept_kgs;
static uint8_t wake_stack[16384] __attribute__((aligned(16)));

/* from the trampoline, in long mode on wake_stack, the kernel's mapping
   and the first GiB's: the CPU as it was, then back into suspend_save */
static void s3_wake(void)
{
    write_cr4(kept_cr4);                /* (OSXSAVE before XCR0; SMEP, SMAP) */
    cpu_resume();                       /* (its TSS: cpu_index works again) */
    if (fpu_xfeatures)
        xsetbv(0, fpu_xfeatures);
    write_cr3(kept_cr3);
    wrmsr(MSR_FS_BASE, kept_fs);
    wrmsr(MSR_GS_BASE, kept_gs);
    wrmsr(MSR_KERNEL_GS_BASE, kept_kgs);
    suspend_jump(&ctx);
}

/* (trap: an NMI while smp_parking) this CPU's context kept, then halted
   until the machine sleeps; it comes back here, by s3_ap_wake, with 1 */
void smp_park_here(void)
{
    int i = cpu_index();
    struct proc *cur = cpus[i].cur;
    if (cur)
        fpu_save(cur->arch.fx);         /* (its registers are cur's: eager switching) */
    ap_cr3[i] = read_cr3();
    ap_fs[i] = rdmsr(MSR_FS_BASE);
    ap_gs[i] = rdmsr(MSR_GS_BASE);
    ap_kgs[i] = rdmsr(MSR_KERNEL_GS_BASE);
    if (suspend_save(&apctx[i]) == 0) {
        cpus[i].online = 0;             /* (no TLB message waits on it now) */
        __asm__ volatile ("wbinvd" ::: "memory");
        __atomic_add_fetch(&nparked, 1, __ATOMIC_SEQ_CST);
        for (;;)
            __asm__ volatile ("cli; hlt");
    }
    if (cur)
        fpu_restore(cur->arch.fx);
}

/* an AP from the trampoline, after the wake: as at boot, then back into
   its smp_park_here */
static void s3_ap_wake(void)
{
    int i = ap_waking;
    write_cr4(kept_cr4);
    cpu_init_ap(i);
    if (fpu_xfeatures)
        xsetbv(0, fpu_xfeatures);
    write_cr3(ap_cr3[i]);
    wrmsr(MSR_FS_BASE, ap_fs[i]);
    wrmsr(MSR_GS_BASE, ap_gs[i]);
    wrmsr(MSR_KERNEL_GS_BASE, ap_kgs[i]);
    apic_ap_init();
    cpus[i].online = 1;
    suspend_jump(&apctx[i]);
}

static int park_others(void)
{
    if (ncpu <= 1)
        return 0;
    nparked = 0;
    smp_parking = 1;
    __asm__ volatile ("mfence" ::: "memory");
    apic_send_nmi_others();
    for (uint64_t until = clock_ns() + 1000000000ULL; nparked < ncpu - 1 && clock_ns() < until; )
        __asm__ volatile ("pause");
    smp_parking = 0;
    if (nparked < ncpu - 1) {
        kprintf("rainyday: S3: %d of %d other CPUs did not stop\n", ncpu - 1 - nparked, ncpu - 1);
        return -EBUSY;                  /* (those that did stay halted: the machine is not safe to go on) */
    }
    return 0;
}

static void wake_others(void)
{
    for (int i = 1; i < MAXCPU; i++) {
        if (!cpus[i].apic_id && i >= ncpu)
            continue;
        if (cpus[i].online || !apctx[i].rip)
            continue;
        if (tramp_setup(s3_ap_wake) < 0)
            return;
        tramp_stack((uint64_t)(ap_stack[i] + sizeof ap_stack[i]));
        ap_waking = i;
        apic_start_cpu(cpus[i].apic_id, WAKE_VECTOR);
        uint64_t until = clock_ns() + 1000000000ULL;
        while (!cpus[i].online && clock_ns() < until)
            __asm__ volatile ("pause" : : : "memory");
        if (!cpus[i].online)
            kprintf("rainyday: S3: CPU %d (APIC id %u) did not come back\n", i, cpus[i].apic_id);
    }
    ap_waking = -1;
}

int arch_suspend_cpu(void)
{
    return cpu_index();
}

int arch_can_suspend(void)
{
    return acpi_aml_has_sleep(3) && acpi.facs && acpi.pm1a_cnt;
}

int arch_suspend(void)
{
    if (!arch_can_suspend())
        return -ENODEV;
    if (cpu_index() != 0)
        return -EAGAIN;                 /* (power.c moves the call to the boot CPU) */
    if (tramp_setup(s3_wake) < 0)
        return -ENOMEM;
    tramp_stack((uint64_t)(wake_stack + sizeof wake_stack));
    uint8_t a, b;
    if (acpi_aml_sleep(3, &a, &b) < 0)  /* _PTS(3) */
        return -ENODEV;
    uint64_t ns = clock_ns();
    __asm__ volatile ("cli");
    memset(apctx, 0, sizeof apctx);
    if (park_others() < 0) {
        __asm__ volatile ("sti");
        acpi_aml_resume(3);
        return -EBUSY;
    }
    if (current)
        fpu_save(current->arch.fx);
    apic_suspend();
    pci_suspend_all();
    acpi_aml_suspend();
    kept_cr3 = read_cr3();
    kept_cr4 = read_cr4();
    kept_fs = rdmsr(MSR_FS_BASE);
    kept_gs = rdmsr(MSR_GS_BASE);
    kept_kgs = rdmsr(MSR_KERNEL_GS_BASE);
    int failed = 0;
    if (suspend_save(&ctx) == 0)
        failed = acpi_suspend_s3(WAKE_VECTOR, a, b) < 0;    /* (returns only if it did not sleep) */
    pic_resume();
    iommu_resume();                     /* (remapping on before the I/O APICs' entries and MSIs) */
    apic_resume();
    tsc_resume(ns);
    serial_resume();
    kbd_resume();
    pci_resume_all();
    wake_others();
    if (current)
        fpu_restore(current->arch.fx);
    __asm__ volatile ("sti");
    acpi_aml_resume(3);
    return failed ? -EIO : 0;
}
