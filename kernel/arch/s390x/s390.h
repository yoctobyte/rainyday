/* Rainyday s390x: what this directory shares (z/Architecture Principles of
   Operation, SA22-7832). */
#ifndef RAINYDAY_ARCH_S390_H
#define RAINYDAY_ARCH_S390_H

/* CR0's bits */
#define CR0_BASE      0xE0UL
#define CR0_SERVICE   0x200UL           /* interruptions: the service processor's */
#define CR0_CLOCK     0x800UL           /* the clock comparator's */
#define CR0_EXT_CALL  0x2000UL          /* another CPU's: external call, */
#define CR0_EMERGENCY 0x4000UL          /* emergency signal */
#define CR0_VECTORS   0x20000UL
#define CR0_AFP       0x40000UL         /* all sixteen floating-point registers */
#define CR0_IEP       0x100000UL        /* pages not to be run */
#define CR0_EDAT      0x800000UL        /* entries for a MiB */
#define CR0_LOW_PROT  0x10000000UL      /* nobody writes addresses 0 to 511 (the kernel's null pointers) */

/* page tables: a region or segment table entry's low bits, and an address space's */
#define RTE_SECOND  0x8UL
#define RTE_THIRD   0x4UL
#define RTE_LEN     0x3UL               /* the table under it is whole: 2048 entries */
#define TBL_INVALID 0x20UL              /* a region's or segment's */
#define TBL_PROTECT 0x200UL
#define TBL_LARGE   0x400UL
#define TBL_NOEXEC  0x100UL
#define PG_NOEXEC   0x100UL
#define PG_PROTECT  0x200UL
#define PG_INVALID  0x400UL
#define ASCE_PRIVATE 0x100UL            /* (its addresses 0 to 511 are like any other) */
#define ASCE_KERNEL (RTE_SECOND | RTE_LEN)
#define ASCE_USER   (RTE_THIRD | RTE_LEN | ASCE_PRIVATE)

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "config.h"
#include "asm/trap.h"
#include "../common/common.h"

extern uint64_t boot_crs[16];           /* bootmap.c: every CPU's control registers, as they begin */
/* without large pages: what of RAM boot.S's map has, and the tables kept to map the others' tables by */
#define EARLY_MIB   64
#define EARLY_SPARE 9
#define SMALL_MAX   (4UL << 30)         /* RAM used then: its tables are 2 KiB a MiB */
#ifdef CONFIG_VIRTIO
void css_ack(uint32_t sch);            /* virtio_ccw.c */
#else
static inline void css_ack(uint32_t sch) { (void)sch; }
#endif
extern uint64_t direct_seg[2048], early_pt[EARLY_MIB + EARLY_SPARE][256];
extern uint64_t kernel_r2[2048], direct_r3[2048], empty_r3[2048];

static inline int facility(int n)       /* STFLE's bit n */
{
    extern uint64_t facilities[4];
    return n < 256 && (facilities[n >> 6] >> (63 - (n & 63)) & 1);
}

struct proc;
void fpu_reload(struct proc *p);        /* thread.c: p->arch.fp, changed, into the CPU */
void cpuinfo_init(void);
int vm_image_wx_ok(void);               /* vm.c: ktest=imagewx */
void irq_count(int line);
void ext_interrupt(uint32_t code, uint32_t param);      /* irq.c */
void io_interrupt(uint32_t sch, uint32_t param);
void sclp_input(uint32_t param);        /* sclp.c: the service processor's interruption */
void sclp_flush(void);                  /* what was written, out */
void sclp_memory(uint64_t *bytes);
void smp_message(uint32_t code);        /* smp.c: another CPU's signal */
void step_load(struct proc *p);         /* thread.c: single stepping, on or off as p's frame says */
#endif
#endif
