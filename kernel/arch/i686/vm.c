/* Rainyday i686: the direct map, the TLB and the top tables, for
   arch/common/vm.c. INVLPG is the CPU's own: the others are asked by message
   (arch/x86_64/smp.c's tlb_shoot). */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../common/common.h"
#include "../x86_64/x86.h"
#include "asm/smp.h"
#include "asm/setup.h"
#include "pt.h"

extern uint64_t boot_pds[4][512];       /* boot.S: the level-2 tables of the kernel's half, 2 and 3 */

static int owed;                        /* tlb_wait has to ask the others */
static uint64_t owed_pml4;

void tlb_inval(uint64_t pml4, uint64_t va)
{
    __asm__ volatile ("invlpg (%0)" : : "r"((uint32_t)va) : "memory");
    owed_pml4 = !owed || owed_pml4 == pml4 ? pml4 : vm_kernel_pml4();   /* (the kernel's: everyone) */
    owed = 1;
}

void tlb_tables(uint64_t pml4, uint64_t va) { tlb_inval(pml4, va); }    /* (INVLPG drops what the CPU keeps of the tables too) */

void tlb_wait(void)
{
    if (owed) {
        owed = 0;
        tlb_shoot(owed_pml4);
    }
}

void tlb_all(void)
{
    write_cr3(read_cr3());
    tlb_shoot(vm_kernel_pml4());
}

void tlb_made(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; }     /* (what was not there is in no TLB) */
void tlb_poll(void) { }
void bkl_taken(void) { }
void kpti_user_flush(void) { }          /* (no PCID: each way out empties the TLB) */
void sync_code(uint64_t pa, uint64_t n) { (void)pa; (void)n; }          /* (instruction fetches see every store) */
void vm_space_new(uint64_t *root) { (void)root; }                       /* (pt_root_alloc did it) */
void vm_space_gone(uint64_t pml4) { (void)pml4; }

/* boot.S mapped all the window; RAM past it is out of reach */
uint64_t arch_direct_map(uint64_t top)
{
    uint64_t lost = 0;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (boot.mmap[i].type == 1 && hi > DIRECT_MAP_SIZE)
            lost += hi - (lo > DIRECT_MAP_SIZE ? lo : DIRECT_MAP_SIZE);
    }
    if (lost)
        kprintf("rainyday: %llu MiB of RAM out of a 32-bit kernel's reach, not used\n", (unsigned long long)lost >> 20);
    for (int i = 0; i < boot.nmods; i++)
        if (boot.mods[i].end > DIRECT_MAP_SIZE)
            panic("the loader put the initramfs past the first 1.5 GiB, out of a 32-bit kernel's reach");
    (void)top;
    return DIRECT_MAP_SIZE;
}

/* EFER.NXE: the no-execute bit, where the CPU has it (else a set bit 63
   would be a reserved one: pt_leaf leaves it out) */
void vm_detect_nx(void)
{
    uint32_t r[4];
    cpuid(0x80000000, 0, r);
    nx_supported = 0;
    if (r[0] >= 0x80000001 && r[0] < 0x90000000) {
        cpuid(0x80000001, 0, r);
        nx_supported = (r[3] >> 20) & 1;
    }
    if (nx_supported)
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1 << 11);
}

/* The image in 4 KiB pages: its code read-only, its constants that and not
   for running, the rest not for running. The same RAM in the direct map is as
   read-only, and nothing there runs but the first 2 MiB's
   page for starting CPUs (smp.c's TRAMP). */
#define IMAGE_PTS 4                     /* 8 MiB: past that it is all data */
static uint64_t image_pt[2][IMAGE_PTS][512] __attribute__((aligned(4096)));

void vm_protect_image(void)             /* (setup.c, before the other CPUs start) */
{
    extern char __executable_start[], _etext[], _data[];
    uint32_t text = (uint32_t)(uintptr_t)__executable_start - KERNEL_VMA;
    uint32_t etext = (uint32_t)(uintptr_t)_etext - KERNEL_VMA, data = (uint32_t)(uintptr_t)_data - KERNEL_VMA;
    if (data > (uint32_t)IMAGE_PTS << 21)
        panic("vm: the kernel's code is larger than IMAGE_PTS");
    uint64_t *direct = &boot_pds[2][0], *image = &boot_pds[3][(KERNEL_VMA >> 21) & 511];
    for (uint32_t pa = 0; pa < (uint32_t)IMAGE_PTS << 21; pa += 4096) {
        uint64_t w = pa >= text && pa < data ? 0 : PTE_W;
        image_pt[0][pa >> 21][pa >> 12 & 511] = pt_leaf(pa, w | (pa >= text && pa < etext ? 0 : PTE_NX), 0);
        image_pt[1][pa >> 21][pa >> 12 & 511] = pt_leaf(pa, w | (pa == 0x7000 ? 0 : PTE_NX), 0);
    }
    for (uint32_t i = 0; i < DIRECT_MAP_SIZE >> 21; i++)
        direct[i] = i < IMAGE_PTS ? pt_table((uint32_t)(uintptr_t)image_pt[1][i] - KERNEL_VMA)
                                  : pt_leaf((uint64_t)i << 21, PTE_W | PTE_PS | PTE_NX, 0);
    for (uint32_t i = 0; i < IMAGE_MAX >> 21; i++)
        image[i] = i < IMAGE_PTS ? pt_table((uint32_t)(uintptr_t)image_pt[0][i] - KERNEL_VMA)
                                 : pt_leaf((uint64_t)i << 21, PTE_W | PTE_PS | PTE_NX, 0);
    write_cr3(read_cr3());
}

/* ktest=imagewx: that, as the tables have it */
static int page_is(uint32_t va, int write, int run)
{
    uint64_t e = boot_pds[va >> 30][va >> 21 & 511];
    if (pt_is_table(e))
        e = ((uint64_t *)P2V(PTE_ADDR(e)))[va >> 12 & 511];
    return (e & PTE_P) && !(e & PTE_W) == !write && (!nx_supported || !(e & PTE_NX) == !!run);
}

int vm_image_wx_ok(void)
{
    extern char _data[], _end[];
    uint32_t code = (uint32_t)(uintptr_t)vm_image_wx_ok, data = (uint32_t)(uintptr_t)_data, bss = (uint32_t)(uintptr_t)_end - 8;
    return page_is(code, 0, 1) && page_is(data - 1, 0, 0) && page_is(data, 1, 0) && page_is(bss, 1, 0) &&
           page_is(code - KERNEL_VMA + DIRECT_MAP, 0, 0) && page_is(data - 1 - KERNEL_VMA + DIRECT_MAP, 0, 0) &&
           page_is(data - KERNEL_VMA + DIRECT_MAP, 1, 0) && page_is(DIRECT_MAP + (32u << 20), 1, 0);
}

void vm_init(void)
{
    vm_up = 1;
    boot_pgd[0] = 0;                    /* boot.S's identity map */
    write_cr3(vm_kernel_pml4());
}

void vm_switch(uint64_t pml4)
{
    if (this_cpu->cr3 != pml4) {
        this_cpu->cr3 = pml4;
        write_cr3(pml4);
    }
}

/* ---- KPTI (0163; entry.S says how, cpu.c what is mapped) ---- */

int kpti_start(void (*map)(uint32_t va, uint32_t len, int write));
static uint64_t kpti_pd[2];             /* the level-2 tables of the kernel's half, 2 and 3, for user mode */

static uint64_t *kpti_table(uint64_t *e)
{
    if (!(*e & PTE_P)) {
        uint64_t t = frame_alloc();
        if (!t)
            panic("kpti: no memory for its tables");
        page_tables++;
        *e = t | PTE_P | PTE_W;
    }
    return P2V(PTE_ADDR(*e));
}

static void kpti_map(uint32_t va, uint32_t len, int write)      /* (of the image) */
{
    for (uint32_t v = va & ~4095u, end = va + len; v < end; v += 4096) {
        uint64_t *pd = kpti_table(&kpti_pd[(v >> 30) - 2]);
        kpti_table(&pd[v >> 21 & 511])[v >> 12 & 511] = pt_leaf(v - KERNEL_VMA, write ? PTE_W | PTE_NX : 0, 0);
    }
}

/* a program's top table: its two level-2 tables, the kernel's two. (An
   entry of this level has no other bit than "present".) */
uint64_t pt_root_alloc(void)
{
    uint64_t root = frame_alloc(), a = root ? frame_alloc() : 0, b = a ? frame_alloc() : 0;
    if (!b) {
        if (a)
            frame_free(a);
        if (root)
            frame_free(root);
        return 0;
    }
    uint64_t *t = P2V(root);
    t[0] = a | PTE_P;
    t[1] = b | PTE_P;
    t[2] = boot_pgd[2];
    t[3] = boot_pgd[3];
    if (kpti_start(kpti_map)) {         /* 4 to 7: what user mode runs on */
        t[4] = t[0];
        t[5] = t[1];
        t[6] = kpti_pd[0] & ~(uint64_t)PTE_W;   /* (no such bit at this level: reserved) */
        t[7] = kpti_pd[1] & ~(uint64_t)PTE_W;
    }
    page_tables += 3;
    return root;
}

void pt_root_free(uint64_t root)        /* (its level-2 tables are gone already) */
{
    frame_free(root);
    page_tables--;
}

/* for the page other CPUs start in: physical addresses at the same virtual
   ones, by the direct map's own table */
uint64_t vm_tramp_tables(void)
{
    uint64_t root = frame_alloc();
    if (root) {
        uint64_t *t = P2V(root);
        t[0] = t[2] = boot_pgd[2];
        t[3] = boot_pgd[3];
    }
    return root;
}
