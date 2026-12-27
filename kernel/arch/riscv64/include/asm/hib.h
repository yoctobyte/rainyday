/* Rainyday riscv64 and riscv32: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S); the rest is set as
   at boot or in struct proc */
struct hib_ctx { unsigned long ra_s[13], sp; };
struct hib_cpu { struct hib_ctx ctx; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the stub runs with paging off) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (the stub's fence.i is for all) */

#include "../../../common/hibernate.h"

#endif
