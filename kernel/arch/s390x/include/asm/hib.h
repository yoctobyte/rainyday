/* Rainyday s390x: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S), and the stack its
   next interruption goes to; the rest is set as at boot or in struct proc */
struct hib_ctx { uint64_t r6_r15[10]; };
struct hib_cpu { struct hib_ctx ctx; uint64_t ksp; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the stub runs without translation) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (the instruction cache follows by itself) */

#include "../../../common/hibernate.h"

#endif
