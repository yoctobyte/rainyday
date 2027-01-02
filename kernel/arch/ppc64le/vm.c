/* Rainyday ppc64le: the TLB and the address spaces, for arch/common/vm.c and
   tlb.c. The CPU finds the tables by a number: the kernel's are process
   0's, for the top quarter of the addresses; a program's are those of the
   process number the CPU has now. Each CPU has 255 numbers for itself and
   takes a new one at each switch, so that a switch forgets nothing; after the last
   it forgets everything and begins again. A TLB has only its own CPU's
   entries to forget, with TLBIEL. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../lib/string.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "ppc64.h"
#include "pt.h"

int pat_wc = 1;
#define PIDS 256                        /* a CPU's, the first not used (CPU 0's is the kernel's) */
_Static_assert(MAXCPU * PIDS == 4096, "process_table");
extern uint64_t process_table[4096 * 2], empty_pgd[8192];
static uint32_t pid_now[MAXCPU];
extern uint64_t page_tables;
uint64_t process_entry(uint64_t root);  /* prom.c */

static uint64_t my_pid(void) { return (uint64_t)cpu_index() * PIDS + pid_now[cpu_index()]; }

/* TLBIEL RB, RS, RIC, PRS = 1, R = 1. RB: bit 10 on: one address, a process number's, all. RIC 0: translations, 2: those, the tables' entries, the process's */
#define TLBIEL(rb, rs, ric) do { \
        register uint64_t b_ __asm__ ("r9") = (rb); \
        register uint64_t s_ __asm__ ("r10") = (rs); \
        __asm__ volatile (".long 0x7C000224 | 10 << 21 | " #ric " << 18 | 3 << 16 | 9 << 11" : : "r"(b_), "r"(s_) : "memory"); \
    } while (0)

void tlb_here_all(void)
{
    __asm__ volatile ("ptesync" : : : "memory");
    TLBIEL(2UL << 10, 0UL, 2);
    if (!cpu_isa31)                     /* (POWER9: set by set) */
        for (uint64_t set = 1; set < 128; set++)
            TLBIEL(set << 12 | 2UL << 10, 0UL, 0);
    __asm__ volatile ("ptesync\n\tisync" : : : "memory");
}

void tlb_drop(uint64_t va)
{
    uint64_t pid = va >= DIRECT_MAP ? 0 : my_pid(), page = va & ~0xFFFUL;
    __asm__ volatile ("ptesync" : : : "memory");
    TLBIEL(page, pid << 32, 0);         /* as a 4 KiB page's, */
    TLBIEL((va & ~0x1FFFFFUL) | 1 << 5, pid << 32, 0);  /* a 2 MiB one's; */
    TLBIEL(1UL << 10, pid << 32, 1);    /* and what is kept of the tables on the way */
    __asm__ volatile ("ptesync\n\tisync" : : : "memory");
}

void tlb_made(uint64_t pml4, uint64_t va)       /* (nothing is remembered of an entry that was not there) */
{
    (void)pml4; (void)va;
    __asm__ volatile ("ptesync\n\tisync" : : : "memory");
}

void code_here(void) { isync_all(); }

/* (POWER9 on: the instruction caches see stores; one ICBI drops what was fetched) */
void sync_code(uint64_t pa, uint64_t n)
{
    (void)pa; (void)n;
    isync_all();
    tlb_code_changed();
}

/* ---- top tables: 64 KiB, of which a program's half is the first 2 KiB: 32 to a 2 MiB block,
   or, with memory short (a block then is not to be had: pmm.c's reserve), 64 KiB by itself ---- */

#define CHUNKS 256
#define ROOT_FRAMES 16
static struct { uint64_t pa; uint32_t used; } chunk[CHUNKS];

static uint64_t root_alone(void)
{
    uint64_t pa = frames_alloc_contig(ROOT_FRAMES, ROOT_FRAMES * PAGE_SIZE);    /* (zeroed) */
    if (pa)
        page_tables += ROOT_FRAMES;
    return pa;
}

uint64_t pt_root_alloc(void)
{
    int empty = -1;
    for (int i = 0; i < CHUNKS; i++) {
        if (!chunk[i].pa) {
            if (empty < 0)
                empty = i;
        } else if (~chunk[i].used) {
            empty = i;
            break;
        }
    }
    if (empty < 0)
        return root_alone();
    if (!chunk[empty].pa) {
        uint64_t pa = frame_alloc_huge();
        if (!pa)
            return root_alone();
        memset(P2V(pa), 0, HUGE_SIZE);
        chunk[empty].pa = pa;
        chunk[empty].used = 0;
        page_tables += 512;
    }
    int k = __builtin_ctz(~chunk[empty].used);
    chunk[empty].used |= 1u << k;
    uint64_t root = chunk[empty].pa + ((uint64_t)k << 16);
    memset(P2V(root), 0, PT_USER_SLOTS * 8);
    return root;
}

void pt_root_free(uint64_t pa)
{
    for (int i = 0; i < CHUNKS; i++) {
        if (!chunk[i].pa || pa < chunk[i].pa || pa >= chunk[i].pa + HUGE_SIZE)
            continue;
        chunk[i].used &= ~(1u << ((pa - chunk[i].pa) >> 16));
        if (!chunk[i].used && i) {      /* (the first stays) */
            frames_free_huge(chunk[i].pa);
            chunk[i].pa = 0;
            page_tables -= 512;
        }
        return;
    }
    for (int i = 0; i < ROOT_FRAMES; i++)
        frame_free(pa + (uint64_t)i * PAGE_SIZE);
    page_tables -= ROOT_FRAMES;
}

/* ---- */

void mmu_cpu_init(void)
{
    pid_now[cpu_index()] = PIDS - 1;    /* (the first switch forgets everything) */
    vm_switch(vm_kernel_pml4());
}

void vm_init(void)
{
    vm_up = 1;
    mmu_cpu_init();
}

void vm_space_new(uint64_t *root) { (void)root; }       /* (the kernel's part is process 0's) */
void vm_space_gone(uint64_t pml4) { (void)pml4; }       /* (every CPU that left it dropped its entries) */

void vm_switch(uint64_t pml4)
{
    int me = cpu_index();
    if (branch_flush && this_cpu->cr3 != pml4 && pml4 != vm_kernel_pml4())
        flush_branches(branch_flush);   /* (0163: Spectre v2) */
    this_cpu->cr3 = pml4;
    tlb_switching();
    if (++pid_now[me] == PIDS) {
        pid_now[me] = 1;
        tlb_here_all();
    }
    uint64_t pid = my_pid();
    process_table[2 * pid] = process_entry(pml4 == vm_kernel_pml4() ? image_phys(empty_pgd) : pml4);
    __asm__ volatile ("ptesync" : : : "memory");
    spr_write(SPR_PID, pid);
    __asm__ volatile ("isync" : : : "memory");
}
