/* Rainyday i686: for hibimage.c and arch/x86_64/suspend.c. */
#ifndef RAINYDAY_ASM_HIB_H
#define RAINYDAY_ASM_HIB_H

#include <stdint.h>
#include "asm/layout.h"

/* what suspend_save keeps (s3ctx.S); pc 0: nothing kept */
struct ctx { uint32_t ebx, esi, edi, ebp, esp, pc; };
int suspend_save(struct ctx *c);
void suspend_jump(struct ctx *c) __attribute__((noreturn));

/* a CPU's state neither there nor in struct proc (hibmap.c). (A program's
   segments are in its frame, its TLS descriptors in struct proc.) */
struct sleep_regs { uint32_t cr3; };
void sleep_regs_keep(struct sleep_regs *r);
void sleep_regs_set(const struct sleep_regs *r);

/* the last step's: page tables of its own (0: no memory) that map the RAM and the
   kernel, all writable, and the stub in a frame, to be run through the direct map */
uint64_t hib_tables(void);
extern char hib_stub[], hib_stub_end[];         /* s3ctx.S: (tables, list, where to, stack), 64 bits each */
void vm_direct_exec(uint64_t pa);       /* the direct map's page with pa runs code, from now */

#define ARCH_HIB_TOP (RAM_BASE + RAM_SIZE)

static inline void arch_hib_page(void *page) { (void)page; }    /* a page just read back: nothing to do for the caches */

#endif
