/* Rainyday x86-64: for hibimage.c (suspend.c has the rest). */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#define ARCH_HIB_TOP (512ull << 30)     /* (the stub's page tables: one PDPT of 1 GiB directories) */

static inline void arch_hib_page(void *page) { (void)page; }    /* a page just read back: nothing to do for the caches */

#endif
