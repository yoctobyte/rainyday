/* Rainyday mips: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S), and its Status
   (which interrupts it takes) and counter; the rest is set as at boot or in struct proc */
struct hib_ctx { uint32_t s0_s7[8], fp, sp, ra; };
struct hib_cpu { struct hib_ctx ctx; uint32_t status; uint64_t cycles; };

#define ARCH_HIB_TOP DIRECT_MAP_SIZE            /* (KSEG0) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (caches_all is for all) */

#include "../../../common/hibernate.h"

#endif
