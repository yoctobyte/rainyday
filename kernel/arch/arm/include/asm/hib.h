/* Rainyday arm: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S); the rest is set as
   at boot or in struct proc (a program's sp and lr are in its frame) */
struct hib_ctx { uint32_t r4_r11[8], sp, lr; };
struct hib_cpu { struct hib_ctx ctx; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the stub has the whole direct map) */

/* a page just read back: out of the data cache, as it may be code (the
   instruction caches are emptied once, by the stub) */
static inline void arch_hib_page(void *page)
{
    uint32_t ctr, a = (uint32_t)(unsigned long)page, end = a + 4096;
    __asm__ volatile ("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));
    for (; a < end; a += 4u << (ctr >> 16 & 0xF))
        __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" : : "r"(a) : "memory");  /* DCCMVAC */
}

#include "../../../common/hibernate.h"

#endif
