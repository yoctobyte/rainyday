/* Rainyday loongarch64: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S); the rest is set as
   at boot or in struct proc */
struct hib_ctx { uint64_t ra, sp, fp_s[10]; };
struct hib_cpu { struct hib_ctx ctx; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the window has all of it) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (the caches agree; hib_stub's ibar is for all) */

#include "../../../common/hibernate.h"

#endif
