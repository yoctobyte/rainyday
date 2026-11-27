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
   ACPI's _WAK. Not yet (each refused, said why): more than one CPU on,
   the IOMMU on, a device a driver holds (none has a resume yet). */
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

int arch_can_suspend(void)
{
    return acpi_aml_has_sleep(3) && acpi.facs && acpi.pm1a_cnt;
}

int arch_suspend(void)
{
    if (!arch_can_suspend())
        return -ENODEV;
    if (ncpu > 1) {
        kprintf("rainyday: S3: %d CPUs on (one only, for now)\n", ncpu);
        return -EBUSY;
    }
    if (iommu_present()) {
        kprintf("rainyday: S3: not with the IOMMU on (for now)\n");
        return -EBUSY;
    }
    if (tramp_setup(s3_wake) < 0)
        return -ENOMEM;
    tramp_stack((uint64_t)(wake_stack + sizeof wake_stack));
    uint8_t a, b;
    if (acpi_aml_sleep(3, &a, &b) < 0)  /* _PTS(3) */
        return -ENODEV;
    uint64_t ns = clock_ns();
    __asm__ volatile ("cli");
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
    apic_resume();
    tsc_resume(ns);
    serial_resume();
    kbd_resume();
    pci_resume_all();
    if (current)
        fpu_restore(current->arch.fx);
    __asm__ volatile ("sti");
    acpi_aml_resume(3);
    return failed ? -EIO : 0;
}
