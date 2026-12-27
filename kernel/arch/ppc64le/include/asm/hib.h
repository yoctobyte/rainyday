/* Rainyday ppc64le: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S); the rest is set as
   at boot or in struct proc */
struct hib_ctx { uint64_t lr, sp, cr, r14_31[18]; };
struct hib_cpu { struct hib_ctx ctx; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the last step reaches all of it: translation off) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (the instruction caches see stores: vm.c) */

#define ARCH_HIB_PCI_RESUMED            /* xics.c: the messages asked for again */

#include "../../../common/hibernate.h"

#endif
