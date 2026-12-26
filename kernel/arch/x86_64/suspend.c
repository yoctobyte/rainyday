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
#include "../../kvm.h"
#include <stdint.h>
#include "apic.h"
#include "irq.h"
#include "tsc.h"
#include "x86.h"
#include "../../dev/screen.h"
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
#include "../../power.h"
#include "../../dev/iommu.h"
#include "../../acpi/acpi.h"

#define WAKE_VECTOR 0x7000              /* the trampoline (smp.c's TRAMP) */
#define MSR_FS_BASE 0xC0000100
#define MSR_GS_BASE 0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102

struct ctx { uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip; };
void vm_direct_exec(uint64_t pa);       /* (vm.c) */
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
    kvm_cpu_lost();                     /* (VMX root operation gone with the sleep: VMXON again when a guest runs) */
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
        arch_switch_out(cur);         /* (its registers are cur's: eager switching) */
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
        arch_switch_in(cur);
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
        arch_switch_out(current);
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
        arch_switch_in(current);
    __asm__ volatile ("sti");
    acpi_aml_resume(3);
    return failed ? -EIO : 0;
}

/* ---- hibernation: S4, an image to disk (ticket 0067; hibimage.c) ----
   The machine frozen as for S3 (the other CPUs parked, every device's
   configuration kept, the context saved), the image written, the disk's
   driver left going while the others are quiet; then the power off. The
   next boot reads it back, then the devices quiet, the other CPUs parked,
   and hib_stub copies the last pages over from a frame of its own on page
   tables of its own, and jumps into s3_wake: the image comes back as from
   S3 (its drivers set their devices up again), and pmm_rebuild makes its
   free list again (free frames are not in the image). The stub's tables
   cover the RAM to its top (2 MiB pages, one table of 1 GiB directories:
   to 512 GiB; past that refused). */
#include "../../dev/blk.h"
#include "../../mm.h"
#include "../../hibimage.h"
#include "asm/hib.h"

extern char __executable_start[], _edata[];
extern char hib_stub[], hib_stub_end[];

/* the kernel as loaded (its code, read-only data and data at the start):
   an image comes back only into the kernel that wrote it */
void arch_hib_mark(void)
{
    hib_sum_add(__executable_start, (uint64_t)(_edata - __executable_start));
}

int arch_hib_region(int i, uint64_t *lo, uint64_t *hi)
{
    (void)i, (void)lo, (void)hi;
    return 0;                           /* (the kernel's own is in boot.mmap's RAM) */
}

/* (an image is written only by a kernel where it was linked: the resume
   stub maps the kernel window at physical 0; a relocated one, by a
   Multiboot2 loader, can still resume an image) */
int arch_can_hibernate(void)
{
    return acpi.pm1a_cnt != 0 && kernel_delta == 0;
}

/* 0: the machine came back from the image (the write's side powered off);
   -errno: it did not go (the devices back as after a failed S3) */
int arch_hibernate(struct blkdev *d)
{
    if (cpu_index() != 0)
        return -EAGAIN;
    uint64_t ns = clock_ns();
    __asm__ volatile ("cli");
    memset(apctx, 0, sizeof apctx);
    if (park_others() < 0) {
        __asm__ volatile ("sti");
        return -EBUSY;
    }
    struct proc *me = current;
    if (me)
        arch_switch_out(me);
    apic_suspend();
    pci_suspend_all();
    acpi_aml_suspend();
    kept_cr3 = read_cr3();
    kept_cr4 = read_cr4();
    kept_fs = rdmsr(MSR_FS_BASE);
    kept_gs = rdmsr(MSR_GS_BASE);
    kept_kgs = rdmsr(MSR_KERNEL_GS_BASE);
    int r, back = 0;
    hib_skip_make();                    /* (before the save: the image's side frees it) */
    if (suspend_save(&ctx) == 0) {
        this_cpu->cur = 0;              /* (its disk polled: nothing may sleep here) */
        r = hib_write(d);
        this_cpu->cur = me;
        if (r == 0) {
            kprintf("rainyday: the image is written; power off\n");
            acpi_poweroff();            /* (returns if it could not) */
            r = -EIO;
        }
    } else {
        this_cpu->cur = me;
        pmm_rebuild(0);                 /* (its free frames hold the booting kernel's leavings) */
        back = 1;
        r = 0;
    }
    pic_resume();
    iommu_resume();
    apic_resume();
    tsc_resume(ns);
    serial_resume();
    kbd_resume();
    pci_resume_all();
    wake_others();
    if (me)
        arch_switch_in(me);
    __asm__ volatile ("sti");
    acpi_aml_resume(back ? 4 : 3);
    return r;
}

/* page tables of the stub's own: 2 MiB pages over the RAM (the first 4 GiB
   at least: the devices' holes are harmless), at 0, in the direct map, and
   the kernel's mapping (its first GiB) */
static uint64_t hib_cr3, hib_code;

int arch_hib_prepare(void)
{
    uint64_t pml4 = frame_alloc(), pdpt = frame_alloc(), kpdpt = frame_alloc(), stub = frame_alloc();
    if (!pml4 || !pdpt || !kpdpt || !stub)
        return -1;
    uint64_t gibs = (hib_ram_top() + (1ull << 30) - 1) >> 30, pd0 = 0;
    if (gibs < 4)
        gibs = 4;
    for (uint64_t i = 0; i < gibs && i < 512; i++) {
        uint64_t pd = frame_alloc();
        if (!pd)
            return -1;
        uint64_t *t = P2V(pd);
        for (int k = 0; k < 512; k++)
            t[k] = ((i << 30) + ((uint64_t)k << 21)) | 0x83;   /* present, writable, 2 MiB */
        ((uint64_t *)P2V(pdpt))[i] = pd | 3;
        if (i == 0)
            pd0 = pd;
    }
    ((uint64_t *)P2V(kpdpt))[510] = pd0 | 3;
    ((uint64_t *)P2V(pml4))[0] = pdpt | 3;
    ((uint64_t *)P2V(pml4))[256] = pdpt | 3;   /* (DIRECT_MAP: slot 256) */
    ((uint64_t *)P2V(pml4))[511] = kpdpt | 3;  /* (KERNEL_VMA: slot 511, then 510) */
    memcpy(P2V(stub), hib_stub, (size_t)(hib_stub_end - hib_stub));
    hib_cr3 = pml4, hib_code = stub;
    return 0;
}

/* everything quiet: the devices (DMA off), the other CPUs, interrupts; then the stub */
void arch_hib_go(struct hib_node *list)
{
    pm_devices_suspend(0);
    __asm__ volatile ("cli");
    if (park_others() < 0)
        kprintf("rainyday: resume: the other CPUs not all parked (going on)\n");
    pci_dma_off_all();
    vm_direct_exec(hib_code);           /* (0194: the direct map runs nothing, but this one jump) */
    void (*go)(uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t))P2V(hib_code);
    go(hib_cr3, (uint64_t)(unsigned long)list, (uint64_t)(unsigned long)s3_wake,
       (uint64_t)(unsigned long)(wake_stack + sizeof wake_stack));
    for (;;)                            /* (the stub does not return) */
        __asm__ volatile ("cli; hlt");
}
