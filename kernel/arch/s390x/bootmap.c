/* Rainyday s390x: before translation is on: the kernel's page tables, the
   control registers, the first CPU's prefix page. This runs at physical
   addresses, so it may take the address of a thing (relative to the code)
   but follow no pointer the image holds. Built without the stack
   protector (arch.mk). */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "s390.h"

#define TABLE __attribute__((aligned(16384), section(".bss.pages")))
uint64_t kernel_r2[2048] TABLE;         /* the home space's top: 4 TiB an entry */
uint64_t direct_r3[2048] TABLE;         /* DIRECT_MAP's: 2 GiB an entry */
uint64_t empty_r3[2048] TABLE;          /* the space of a CPU that runs no program */
uint64_t direct_seg[2048] TABLE;         /* its first 2 GiB, by the MiB */
uint64_t early_pt[EARLY_MIB + EARLY_SPARE][256] __attribute__((aligned(4096), section(".bss.pages")));
static uint64_t low_r3[2048] TABLE, low_seg[2048] TABLE;
static uint64_t low_pt[256] __attribute__((aligned(4096), section(".bss.pages")));

uint64_t boot_crs[16];
uint64_t facilities[4] __attribute__((aligned(8)));

extern char _start[], _etext[], __data_start[], _end[], svc_entry[], pgm_entry[], ext_entry[], io_entry[], mcheck_entry[], secondary_start[];
extern uint64_t __stack_chk_guard;
int limit_branches;                     /* cpuinfo.c */

static uint64_t virt(const void *p) { return (uint64_t)p | DIRECT_MAP; }

/* a prefix page (at its physical address, or in the direct map): where interruptions go */
void lowcore_fill(struct lowcore *lc, uint64_t index);
void lowcore_fill(struct lowcore *lc, uint64_t index)
{
    uint64_t guard = virt(&__stack_chk_guard) - 0x28;   /* (the compiler's code: at a0:a1 + 0x28) */
#define TO(new, entry) (lc->new[0] = PSW_KERNEL, lc->new[1] = virt(entry))
    TO(ext_new, ext_entry);
    TO(svc_new, svc_entry);
    TO(pgm_new, pgm_entry);
    TO(io_new, io_entry);
    TO(mcheck_new, mcheck_entry);
    lc->restart_new[0] = PSW_64;
    lc->restart_new[1] = virt(secondary_start) & ~(uint64_t)DIRECT_MAP;
    lc->index = index;
    lc->limit_branches = (uint8_t)limit_branches;
    lc->guard[0] = (uint32_t)(guard >> 32);
    lc->guard[1] = (uint32_t)guard;
}

static void empty(uint64_t *table, uint64_t e)
{
    for (int i = 0; i < 2048; i++)
        table[i] = e;
}

void boot_map(void);
void boot_map(void)
{
    register uint64_t n __asm__("0") = 3;
    __asm__ volatile ("stfle %1" : "+d"(n), "=Q"(facilities) : : "cc", "memory");

    empty(kernel_r2, RTE_SECOND | TBL_INVALID);
    empty(direct_r3, RTE_THIRD | TBL_INVALID);
    empty(empty_r3, RTE_THIRD | TBL_INVALID);
    empty(low_r3, RTE_THIRD | TBL_INVALID);
    empty(low_seg, TBL_INVALID);
    for (int i = 0; i < 256; i++)
        low_pt[i] = PG_INVALID;
    uint64_t nx = facility(130) ? TBL_NOEXEC : 0;
    low_pt[0] = PG_PROTECT | nx;        /* (read by the last instruction of every way out: entry.S) */
    low_pt[LOWCORE >> 12] = nx;
    low_pt[(LOWCORE >> 12) + 1] = 0x1000 | nx;
    low_seg[0] = (uint64_t)low_pt;
    low_r3[0] = (uint64_t)low_seg | RTE_THIRD | RTE_LEN;
    kernel_r2[0] = (uint64_t)low_r3 | RTE_SECOND | RTE_LEN;

    /* the first 2 GiB by the MiB, those with the image by pages: its code is
       read-only and all that is to be run, its constants are read-only. A CPU
       without entries for a MiB (QEMU's emulated ones): the first EARLY_MIB
       by pages, the rest is vm_map_ram's */
    for (uint64_t i = 0; i < 2048; i++) {
        direct_seg[i] = facility(8) ? i << 20 | TBL_LARGE | nx : TBL_INVALID;
        if (i >= EARLY_MIB || (facility(8) && i << 20 >= (uint64_t)_end))
            continue;
        for (uint64_t k = 0; k < 256; k++) {
            uint64_t pa = i << 20 | k << 12;
            early_pt[i][k] = pa | (pa < (uint64_t)_start || pa >= (uint64_t)__data_start ? nx :
                                   pa < (uint64_t)_etext ? PG_PROTECT : PG_PROTECT | nx);
        }
        direct_seg[i] = (uint64_t)early_pt[i];
    }
    direct_r3[0] = (uint64_t)direct_seg | RTE_THIRD | RTE_LEN;
    kernel_r2[DIRECT_MAP >> 42 & 2047] = (uint64_t)direct_r3 | RTE_SECOND | RTE_LEN;

    for (int i = 0; i < 16; i++)
        boot_crs[i] = 0;
    boot_crs[0] = CR0_BASE | CR0_SERVICE | CR0_CLOCK | CR0_EMERGENCY | CR0_EXT_CALL | CR0_AFP | CR0_EDAT | CR0_LOW_PROT |
                  (facility(129) ? CR0_VECTORS : 0) | (facility(130) ? CR0_IEP : 0);
    boot_crs[1] = boot_crs[7] = (uint64_t)empty_r3 | ASCE_USER;
    boot_crs[6] = 0xFF000000;           /* every device's interruption */
    boot_crs[13] = (uint64_t)kernel_r2 | ASCE_KERNEL;
    lowcore_fill((struct lowcore *)0, 0);
}
