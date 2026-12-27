/* Rainyday mips: the TLB, which software fills (boot.S), and the caches, for
   arch/common/vm.c and tlb.c. The TLB has one address space at a time: a switch
   empties it (16 to 64 entries: less than numbering spaces would cost).

   The caches are looked up by virtual address. Where one way of the data
   cache is larger than a page (many 24K's: 8 KiB), two mappings of a page
   could each have a copy of a line: a frame is only mapped at addresses that
   have it in the same place as KSEG0 has (mm.h's colours). QEMU has no
   caches to differ, but cachecolours=2, 4 or 8 on the command line has the
   rule kept all the same, and vm_map says where it is not. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "asm/smp.h"
#include "../common/common.h"
#include "mips.h"
#include "pt.h"

extern uint64_t empty_pgd[512];         /* boot.S */
void tlb_empty(void);
void tlb_drop_page(uint32_t va);

int pat_wc = 0;                         /* (write-combining: uncached) */

void tlb_here_all(void) { tlb_empty(); }
void tlb_drop(uint64_t va) { tlb_drop_page((uint32_t)va); }

/* A pair of pages is one entry, so one that was not there may be in the TLB
   as such beside its neighbour: dropped too. (Another CPU's faults once more
   and trap() drops it there; kernel memory: tlb.c) */
void tlb_made(uint64_t pml4, uint64_t va)
{
    int kernel = pml4 == vm_kernel_pml4();
    if (kernel || pml4 == this_cpu->cr3)
        tlb_drop_page((uint32_t)va);
    if (kernel)
        tlb_maps_changed();
}

#define cache(op, at) __asm__ volatile (".set push\n\t.set mips32r2\n\tcache %0, 0(%1)\n\t.set pop" : : "i"(op), "r"(at) : "memory")

/* one of Config1's caches: its line, and the whole of it in bytes; 0: none */
static uint32_t cache_size(int shift, uint32_t *line)
{
    uint32_t c = read_c0(16, 1) >> shift, l = c >> 3 & 7, s = c >> 6 & 7;
    *line = l ? 2u << l : 0;
    return *line * (s == 7 ? 32 : 64u << s) * ((c & 7) + 1);
}

/* how many places a page can have in the data cache (cpu_init: before any
   frame is given out). Config7.AR, on MIPS's own cores: the cache sorts it
   out itself */
void cache_colours(void)
{
    uint32_t line, size = cache_size(7, &line), way = size / ((read_c0(16, 1) >> 7 & 7) + 1);
    int more = (read_c0(16, 1) >> 31) && (read_c0(16, 2) >> 31);
    if (more && (read_c0(15, 0) >> 16 & 0xFF) == 1 && (read_c0(16, 7) >> 16 & 1))
        way = 0;
    uint32_t n = cmdline_has("cachecolours=8") ? 8 : cmdline_has("cachecolours=4") ? 4 :
                 cmdline_has("cachecolours=2") ? 2 : way / PAGE_SIZE;
    if (n > ARCH_PAGE_COLOURS)
        panic("a way of the data cache is larger than 32 KiB");
    colour_mask = n > 1 ? n - 1 : 0;
    if (colour_mask)
        kprintf("rainyday: a page has %u places in the data cache: frames are given by colour\n", n);
}

void code_here(void)
{
    uint32_t line, size = cache_size(16, &line);
    for (uint32_t a = KSEG0; size && a < KSEG0 + size; a += line)
        cache(0x00, a);                 /* by its place, gone */
    __asm__ volatile ("sync\n\tehb");
}

void caches_all(void)
{
    uint32_t line, size = cache_size(7, &line);
    for (uint32_t a = KSEG0; size && a < KSEG0 + size; a += line)
        cache(0x01, a);                 /* by its place, written back and gone */
    __asm__ volatile ("sync");
    code_here();
}

/* bytes at pa about to be run as code: out of the data cache, and the
   instruction cache emptied (a program's address for them may be in another
   place of it than the kernel's) */
void sync_code(uint64_t pa, uint64_t n)
{
    uint32_t line, size = cache_size(7, &line), a = (uint32_t)(unsigned long)P2V(pa), end = a + (uint32_t)n;
    if (size)
        for (a &= ~(line - 1); a < end; a += line)
            cache(0x19, a);             /* hit, written back */
    __asm__ volatile ("sync");
    code_here();
    tlb_code_changed();
}

void vm_init(void)
{
    vm_up = 1;
    vm_switch(vm_kernel_pml4());
}

/* under the big lock */
void vm_switch(uint64_t pml4)
{
    int same = this_cpu->cr3 == pml4;
    this_cpu->cr3 = pml4;
    tlb_switching();
    if (same)
        return;
    cpu_entries[cpu_index()].pgd = (uint32_t)(unsigned long)(pml4 == vm_kernel_pml4() ? (void *)empty_pgd : P2V(pml4));
    tlb_empty();
}

void vm_space_new(uint64_t *root) { (void)root; }
void vm_space_gone(uint64_t pml4) { (void)pml4; }
