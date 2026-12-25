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

/* ---- hibernation: S4, an image to disk (ticket 0067) ----
   The machine frozen as for S3 (the other CPUs parked, every device's
   configuration kept, the context saved), then every page of its state
   (frame_in_image: what the allocator has given out, and the RAM it does
   not manage: the kernel image, its arrays, low memory) written to the
   resume disk with polled I/O, its driver left going while the others
   are quiet; then the power off. The pages go as extents (runs of frames)
   after a header and the extent list; the header last, so a part-written
   image is never taken. The next boot (resume=, the same kernel: a sum of
   its image as loaded) reads them back before /init: a page whose frame
   is free here straight into it (those frames first kept off the free
   list), the others (the booting kernel's own: its image above all) into
   frames the image does not use; then the devices quiet, the other CPUs
   parked, and hib_stub copies those over from a frame of its own on page
   tables of its own, and jumps into s3_wake: the image comes back as from
   S3 (its drivers set their devices up again), and pmm_rebuild makes its
   free list again (free frames are not in the image). The stub's tables
   cover the RAM to its top (2 MiB pages, one table of 1 GiB directories:
   to 512 GiB; past that refused). */
#include "../../dev/blk.h"
#include "../../mm.h"
#include "../../lib/lz.h"
#include "../../kmalloc.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"

extern char __executable_start[], _edata[];
extern char hib_stub[], hib_stub_end[];

#define HIB_MAGIC   0x5341424e52494148ull   /* "HAIRNBAS": its first page */
#define HIB_MAXEXT  8192
#define HIB_TOP     (512ull << 30)          /* (the stub's page tables: one PDPT of 1 GiB directories) */

struct hib_ext { uint64_t pa, n; };
static struct hib_head {
    uint64_t magic, sum, ram_pages, next, npages;
    uint64_t check;                     /* the page stream's check (stream_check) */
    uint8_t pad[4096 - 48];
} hib_head __attribute__((aligned(4096)));
static struct hib_ext hib_ext[HIB_MAXEXT] __attribute__((aligned(4096)));
static uint64_t hib_sum;

/* the kernel as loaded (its code, read-only data and data at the start):
   an image comes back only into the kernel that wrote it */
void arch_hib_mark(void)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (const uint8_t *p = (const uint8_t *)__executable_start; p < (const uint8_t *)_edata; p++)
        h = (h ^ *p) * 0x100000001b3ull;
    hib_sum = h;
}

/* the end of the highest RAM: what the stub's tables must reach */
static uint64_t ram_top(void)
{
    uint64_t top = 0;
    for (int i = 0; i < boot.nmmap; i++)
        if (boot.mmap[i].type == 1 && boot.mmap[i].addr + boot.mmap[i].len > top)
            top = boot.mmap[i].addr + boot.mmap[i].len;
    return top;
}

static uint64_t ram_pages(void)
{
    uint64_t n = 0;
    for (int i = 0; i < boot.nmmap; i++)
        if (boot.mmap[i].type == 1)
            n += boot.mmap[i].len / PAGE_SIZE;
    return n;
}

/* the block cache's empty buffers (bcache_drop_idle): their frames, a
   bit each, left out of the image (0: none could be had, all go in) */
static uint8_t *hib_skip;
static uint64_t hib_skip_frames;

static void hib_skip_make(void)
{
    hib_skip_frames = ram_top() / PAGE_SIZE;
    hib_skip = kzalloc((hib_skip_frames + 7) / 8);
    if (!hib_skip)
        return;
    for (int i = 0; i < bcache_nbuf(); i++) {
        void *data = bcache_empty_data(i);
        if (!data)
            continue;
        uint64_t pa = vm_lookup(vm_kernel_pml4(), (uint64_t)(unsigned long)data);
        if (pa && pa / PAGE_SIZE < hib_skip_frames && !((uint64_t)(unsigned long)data & (PAGE_SIZE - 1)))
            hib_skip[pa / PAGE_SIZE / 8] |= (uint8_t)(1 << (pa / PAGE_SIZE % 8));
    }
}

static int hib_skipped(uint64_t pa)
{
    uint64_t f = pa / PAGE_SIZE;
    return hib_skip && f < hib_skip_frames && (hib_skip[f / 8] >> (f % 8) & 1);
}

/* the extents of the image (in hib_ext); -1: too many, or RAM past HIB_TOP */
static int hib_extents(uint64_t *next, uint64_t *npages)
{
    uint64_t k = 0, pages = 0;
    for (int i = 0; i < boot.nmmap; i++) {
        if (boot.mmap[i].type != 1)
            continue;
        uint64_t a = PAGE_ROUND_UP(boot.mmap[i].addr), e = PAGE_ROUND_DOWN(boot.mmap[i].addr + boot.mmap[i].len);
        for (uint64_t pa = a; pa < e; pa += PAGE_SIZE) {
            if (!frame_in_image(pa) || hib_skipped(pa))
                continue;
            if (pa >= HIB_TOP)
                return -1;
            if (k && hib_ext[k - 1].pa + hib_ext[k - 1].n * PAGE_SIZE == pa)
                hib_ext[k - 1].n++;
            else if (k == HIB_MAXEXT)
                return -1;
            else
                hib_ext[k++] = (struct hib_ext){ pa, 1 };
            pages++;
        }
    }
    *next = k;
    *npages = pages;
    return 0;
}

/* ---- the image's pages as a stream (lib/lz.c): after the extent list,
   for each page in extent order a 16-bit length, 0 for a page of zeros,
   4096 for one kept as it is, else that many bytes of LZ4 block; packed
   into whole requests. Its buffers are static: nothing is allocated while
   the image is made, and the booting kernel reads through the same. ---- */
#define HIB_IO      (BLK_MAX_SECTORS * 512)
static struct {
    uint8_t io[HIB_IO];
    uint8_t page[PAGE_SIZE];
    struct lz_state lz;
} hib_scratch __attribute__((aligned(4096)));
#define hib_io   hib_scratch.io
#define hib_page hib_scratch.page
#define hib_lz   hib_scratch.lz
static uint32_t hib_fill;               /* bytes in hib_io: to write, or (reading) the next to take */
static uint64_t hib_sect, hib_end;      /* the next sector of the stream; the disk's end */
static struct blkdev *hib_dev;
/* the stream's check: its bytes as they go to the disk and come back
   (FNV-1a). Not the pages': some change while the image is written (the
   writer's stack, these counters, the disk's rings), harmless as they are
   not used after a resume, but never the same twice. */
static uint64_t hib_check;

static void stream_check(const uint8_t *b, uint32_t n)
{
    uint64_t h = hib_check;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    hib_check = h;
}

static int put_bytes(const void *p, uint32_t n)
{
    const uint8_t *b = p;
    while (n) {
        uint32_t k = HIB_IO - hib_fill < n ? HIB_IO - hib_fill : n;
        memcpy(hib_io + hib_fill, b, k);
        stream_check(hib_io + hib_fill, k);
        hib_fill += k, b += k, n -= k;
        if (hib_fill == HIB_IO) {
            if (hib_sect + BLK_MAX_SECTORS > hib_end)
                return -ENOSPC;
            if (blk_io(hib_dev, hib_sect, hib_io, BLK_MAX_SECTORS, 1) < 0)
                return -EIO;
            hib_sect += BLK_MAX_SECTORS;
            hib_fill = 0;
        }
    }
    return 0;
}

static int put_flush(void)
{
    if (!hib_fill)
        return 0;
    uint32_t ns = (hib_fill + 511) / 512;
    memset(hib_io + hib_fill, 0, ns * 512 - hib_fill);
    if (hib_sect + ns > hib_end)
        return -ENOSPC;
    if (blk_io(hib_dev, hib_sect, hib_io, ns, 1) < 0)
        return -EIO;
    hib_sect += ns;
    hib_fill = 0;
    return 0;
}

static int put_page(const uint8_t *pg)
{
    const uint64_t *w = (const uint64_t *)pg;
    int zero = 1;
    for (unsigned i = 0; i < PAGE_SIZE / 8; i++)
        if (w[i]) {
            zero = 0;
            break;
        }
    uint16_t len = 0;
    if (zero)
        return put_bytes(&len, 2);
    uint32_t n = lz_compress(&hib_lz, pg, PAGE_SIZE, hib_page, PAGE_SIZE - 1);
    len = n ? (uint16_t)n : PAGE_SIZE;
    int r = put_bytes(&len, 2);
    return r < 0 ? r : put_bytes(n ? hib_page : pg, len);
}

static int get_bytes(void *p, uint32_t n)
{
    uint8_t *b = p;
    while (n) {
        if (hib_fill == HIB_IO) {
            if (blk_io(hib_dev, hib_sect, hib_io, BLK_MAX_SECTORS, 0) < 0)
                return -EIO;
            hib_sect += BLK_MAX_SECTORS;
            hib_fill = 0;
        }
        uint32_t k = HIB_IO - hib_fill < n ? HIB_IO - hib_fill : n;
        memcpy(b, hib_io + hib_fill, k);
        stream_check(hib_io + hib_fill, k);
        hib_fill += k, b += k, n -= k;
    }
    return 0;
}

/* the next page of the stream into dst: 0, or -1 (a read failed, or it is malformed) */
static int get_page(uint8_t *dst)
{
    uint16_t len;
    if (get_bytes(&len, 2) < 0 || len > PAGE_SIZE)
        return -1;
    if (len == 0)
        memset(dst, 0, PAGE_SIZE);
    else if (len == PAGE_SIZE) {
        if (get_bytes(dst, PAGE_SIZE) < 0)
            return -1;
    } else if (get_bytes(hib_page, len) < 0 || lz_decompress(hib_page, len, dst, PAGE_SIZE) < 0)
        return -1;
    return 0;
}

static uint64_t ext_pages(uint64_t next)
{
    return (next * sizeof(struct hib_ext) + PAGE_SIZE - 1) / PAGE_SIZE;
}

/* (polled: no process here) the image to d; 0, or -errno */
static int hib_write(struct blkdev *d)
{
    uint64_t next, np;
    int r = hib_extents(&next, &np);
    kfree(hib_skip);                    /* (its frames were counted in already, or not: no matter now) */
    hib_skip = 0;
    if (r < 0)
        return -ENOMEM;
    uint64_t sect = 8 * (1 + ext_pages(next));
    if (sect >= d->sectors)
        return -ENOSPC;
    for (uint64_t i = 0; i < ext_pages(next); i++)
        if (blk_io(d, 8 + 8 * i, (uint8_t *)hib_ext + i * PAGE_SIZE, 8, 1) < 0)
            return -EIO;
    hib_dev = d, hib_sect = sect, hib_end = d->sectors, hib_fill = 0, hib_check = 0xcbf29ce484222325ull;
    for (uint64_t x = 0; x < next; x++)
        for (uint64_t j = 0; j < hib_ext[x].n; j++)
            if ((r = put_page(P2V(hib_ext[x].pa + j * PAGE_SIZE))) < 0 || (j + 1 == hib_ext[x].n && x + 1 == next &&
                                                                         (r = put_flush()) < 0)) {
                if (r == -ENOSPC)
                    kprintf("rainyday: hibernation: the image (%llu MiB of memory) does not fit in %s's %llu MiB\n",
                            (unsigned long long)(np >> 8), d->name, (unsigned long long)(d->sectors >> 11));
                return r;
            }
    kprintf("rainyday: hibernation: %llu MiB of memory in %llu MiB\n", (unsigned long long)(np >> 8),
            (unsigned long long)((hib_sect - sect) >> 11));
    memset(&hib_head, 0, sizeof hib_head);
    hib_head.magic = HIB_MAGIC;
    hib_head.sum = hib_sum;
    hib_head.ram_pages = ram_pages();
    hib_head.next = next;
    hib_head.npages = np;
    hib_head.check = hib_check;
    if (blk_io(d, 0, &hib_head, 8, 1) < 0)
        return -EIO;
    if (d->disk->flush && d->disk->flush(d->disk) < 0)
        return -EIO;
    return 0;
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
        fpu_save(me->arch.fx);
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
        fpu_restore(me->arch.fx);
    __asm__ volatile ("sti");
    acpi_aml_resume(back ? 4 : 3);
    return r;
}

/* (at boot, the restore side) is pa a frame of the image: hib_ext is in order */
static int in_image(uint64_t pa)
{
    uint64_t lo = 0, hi = hib_head.next;
    while (lo < hi) {
        uint64_t m = (lo + hi) / 2;
        if (pa < hib_ext[m].pa)
            hi = m;
        else if (pa >= hib_ext[m].pa + hib_ext[m].n * PAGE_SIZE)
            lo = m + 1;
        else
            return 1;
    }
    return 0;
}

/* the waiting list's nodes: [next, count, pairs] in a frame each */
struct hib_node { uint64_t next, count; uint64_t pair[255][2]; };

/* at boot, before /init: an image on d taken back (does not return), or
   none there (or not this kernel's, or no room: said why) and the boot
   goes on */
void arch_hib_resume(struct blkdev *d)
{
    if (blk_io(d, 0, &hib_head, 8, 0) < 0 || hib_head.magic != HIB_MAGIC)
        return;
    if (hib_head.sum != hib_sum || hib_head.ram_pages != ram_pages() || hib_head.next > HIB_MAXEXT) {
        kprintf("rainyday: %s: an image of another kernel or machine: not taken\n", d->name);
        return;
    }
    for (uint64_t i = 0; i < ext_pages(hib_head.next); i++)
        if (blk_io(d, 8 + 8 * i, (uint8_t *)hib_ext + i * PAGE_SIZE, 8, 0) < 0)
            return;
    kprintf("rainyday: resuming from %s: %llu MiB in %llu runs\n", d->name,
            (unsigned long long)(hib_head.npages >> 8), (unsigned long long)hib_head.next);
    pmm_rebuild(in_image);              /* (the image's frames kept from the allocator from now) */
    hib_dev = d, hib_sect = 8 * (1 + ext_pages(hib_head.next)), hib_fill = HIB_IO, hib_check = 0xcbf29ce484222325ull;
    struct hib_node *list = 0, *node = 0;
    for (uint64_t x = 0; x < hib_head.next; x++)
        for (uint64_t j = 0; j < hib_ext[x].n; ) {
            uint64_t pa = hib_ext[x].pa + j * PAGE_SIZE;
            if (frame_is_ram(pa) && frame_refs(pa) == 0) {
                if (get_page(P2V(pa)) < 0)  /* free here: straight into place */
                    goto fail;
                j++;
                continue;
            }
            uint64_t safe = frame_alloc();
            if (!node || node->count == 255) {
                uint64_t n = frame_alloc();
                if (!n)
                    goto nomem;
                struct hib_node *nn = P2V(n);
                if (node)
                    node->next = (uint64_t)(unsigned long)nn;
                else
                    list = nn;
                node = nn;
            }
            if (!safe)
                goto nomem;
            if (get_page(P2V(safe)) < 0)
                goto fail;
            node->pair[node->count][0] = (uint64_t)(unsigned long)P2V(pa);
            node->pair[node->count++][1] = (uint64_t)(unsigned long)P2V(safe);
            j++;
        }
    if (hib_check != hib_head.check)
        goto fail;                      /* (damaged where the decoder could not tell) */
    /* the image is used once: a crash from here boots afresh */
    uint64_t magic = hib_head.magic;
    hib_head.magic = 0;
    if (blk_io(d, 0, &hib_head, 8, 1) < 0)
        goto fail;
    hib_head.magic = magic;
    if (d->disk->flush)
        d->disk->flush(d->disk);
    /* page tables of the stub's own: 2 MiB pages over the RAM (the first 4
       GiB at least: the devices' holes are harmless), at 0, in the direct
       map, and the kernel's mapping (its first GiB) */
    uint64_t pml4 = frame_alloc(), pdpt = frame_alloc(), kpdpt = frame_alloc(), stub = frame_alloc();
    if (!pml4 || !pdpt || !kpdpt || !stub)
        goto nomem;
    uint64_t gibs = (ram_top() + (1ull << 30) - 1) >> 30, pd0 = 0;
    if (gibs < 4)
        gibs = 4;
    for (uint64_t i = 0; i < gibs && i < 512; i++) {
        uint64_t pd = frame_alloc();
        if (!pd)
            goto nomem;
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
    /* everything quiet: the devices (DMA off), the other CPUs, interrupts */
    pci_pm_suspend();
    __asm__ volatile ("cli");
    if (park_others() < 0)
        kprintf("rainyday: resume: the other CPUs not all parked (going on)\n");
    pci_dma_off_all();
    vm_direct_exec(stub);               /* (0194: the direct map runs nothing, but this one jump) */
    void (*go)(uint64_t, uint64_t, uint64_t, uint64_t) = (void (*)(uint64_t, uint64_t, uint64_t, uint64_t))P2V(stub);
    go(pml4, (uint64_t)(unsigned long)list, (uint64_t)(unsigned long)s3_wake,
       (uint64_t)(unsigned long)(wake_stack + sizeof wake_stack));
nomem:
    kprintf("rainyday: resume from %s: no memory to read the image into\n", d->name);
    goto out;
fail:
    kprintf("rainyday: resume from %s: a read failed, or the image is damaged\n", d->name);
out:
    pmm_rebuild(0);                     /* (the boot goes on: every free frame again) */
}
