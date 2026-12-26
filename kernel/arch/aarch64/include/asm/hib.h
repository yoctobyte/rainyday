/* Rainyday aarch64: for hibimage.c (hibernate.c has the rest). */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S), and what is not set
   as at boot nor in struct proc */
struct hib_ctx { uint64_t x19_x30[12], sp; };
struct hib_cpu {
    struct hib_ctx ctx;
    uint64_t tls, sp_el0, mdscr;
};

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the stub has the whole direct map) */

/* a page just read back: out of the data cache, as it may be code (the
   instruction caches are emptied once, by the stub) */
static inline void arch_hib_page(void *page)
{
    uint64_t ctr;
    __asm__ volatile ("mrs %0, ctr_el0" : "=r"(ctr));
    for (uint64_t a = (uint64_t)page, end = a + 4096; a < end; a += 4UL << (ctr >> 16 & 0xF))
        __asm__ volatile ("dc cvac, %0" : : "r"(a) : "memory");
}

#include "../../../common/hibernate.h"

#endif
