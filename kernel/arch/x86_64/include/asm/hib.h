/* Rainyday x86-64: for hibimage.c and suspend.c (i686 has its own). */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>

/* what suspend_save keeps (s3ctx.S); pc 0: nothing kept */
struct ctx { uint64_t rbx, rbp, r12, r13, r14, r15, rsp, pc; };
int suspend_save(struct ctx *c);
void suspend_jump(struct ctx *c) __attribute__((noreturn));

/* a CPU's state neither there nor in struct proc (hibmap.c) */
struct sleep_regs { uint64_t cr3, fs, gs, kgs; };
void sleep_regs_keep(struct sleep_regs *r);
void sleep_regs_set(const struct sleep_regs *r);

/* the last step's: page tables of its own (0: no memory) that map the RAM and the
   kernel, all writable, and the stub in a frame, to be run through the direct map */
uint64_t hib_tables(void);
extern char hib_stub[], hib_stub_end[];         /* s3ctx.S: (tables, list, where to, stack) */
void vm_direct_exec(uint64_t pa);       /* the direct map's page with pa runs code, from now */

#define ARCH_HIB_TOP (512ull << 30)     /* (the stub's page tables: one PDPT of 1 GiB directories) */

static inline void arch_hib_page(void *page) { (void)page; }    /* a page just read back: nothing to do for the caches */

#endif
