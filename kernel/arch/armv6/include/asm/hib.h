/* Rainyday armv6: for hibimage.c and arch/common/hibernate.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* a CPU's registers: what suspend_save keeps (hibstub.S); the rest is set as
   at boot or in struct proc (a program's sp and lr are in its frame) */
struct hib_ctx { uint32_t r4_r11[8], sp, lr; };
struct hib_cpu { struct hib_ctx ctx; };

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)      /* (the direct map) */

static inline void arch_hib_page(void *page) { (void)page; }    /* (the stub does both caches, whole) */

#include "../../../common/hibernate.h"

#endif
