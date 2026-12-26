/* Rainyday loongarch64: control registers, for this directory (the LoongArch
   Reference Manual, volume 1). */
#ifndef RAINYDAY_ARCH_LOONGARCH_H
#define RAINYDAY_ARCH_LOONGARCH_H

#define CSR_CRMD      0x0
#define CSR_PRMD      0x1
#define CSR_EUEN      0x2               /* 1 FP, 2 LSX, 4 LASX */
#define CSR_ECFG      0x4
#define CSR_ESTAT     0x5
#define CSR_ERA       0x6
#define CSR_BADV      0x7
#define CSR_EENTRY    0xc
#define CSR_ASID      0x18
#define CSR_PGDL      0x19
#define CSR_PGDH      0x1a
#define CSR_PGD       0x1b
#define CSR_PWCL      0x1c
#define CSR_PWCH      0x1d
#define CSR_STLBPS    0x1e
#define CSR_CPUID     0x20
#define CSR_KS0       0x30
#define CSR_KS1       0x31
#define CSR_KS3       0x33
#define CSR_TCFG      0x41
#define CSR_TICLR     0x44
#define CSR_TLBRENTRY 0x88
#define CSR_TLBRSAVE  0x8b
#define CSR_TLBRELO0  0x8c
#define CSR_TLBRELO1  0x8d
#define CSR_TLBREHI   0x8e
#define CSR_MERRENTRY 0x93
#define CSR_DMW0      0x180

/* IOCSR: this core's interrupt registers */
#define IOCSR_IPI_STATUS 0x1000
#define IOCSR_IPI_EN     0x1004
#define IOCSR_IPI_CLEAR  0x100c
#define IOCSR_MBUF0      0x1020
#define IOCSR_IPI_SEND   0x1040
#define IOCSR_MBUF_SEND  0x1048

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/trap.h"
#include "../common/common.h"

#define csr_read(r) ({ uint64_t v_; __asm__ volatile ("csrrd %0, %1" : "=r"(v_) : "i"(r) : "memory"); v_; })
#define csr_write(r, v) ({ uint64_t v_ = (v); __asm__ volatile ("csrwr %0, %1" : "+r"(v_) : "i"(r) : "memory"); })
static inline uint32_t iocsr_read(uint32_t r)
{
    uint32_t v;
    __asm__ volatile ("iocsrrd.w %0, %1" : "=r"(v) : "r"(r) : "memory");
    return v;
}
static inline void iocsr_write(uint32_t r, uint32_t v)
{
    __asm__ volatile ("dbar 0\n\tiocsrwr.w %0, %1" : : "r"(v), "r"(r) : "memory");
}
static inline uint64_t iocsr_read64(uint32_t r)
{
    uint64_t v;
    __asm__ volatile ("iocsrrd.d %0, %1" : "=r"(v) : "r"(r) : "memory");
    return v;
}
static inline void iocsr_write64(uint32_t r, uint64_t v)
{
    __asm__ volatile ("dbar 0\n\tiocsrwr.d %0, %1" : : "r"(v), "r"(r) : "memory");
}
static inline uint32_t cpucfg(uint32_t n)
{
    uint32_t v;
    __asm__ volatile ("cpucfg %0, %1" : "=r"(v) : "r"(n));
    return v;
}

extern int cpu_vectors;                 /* cpuinfo.c: 1 none, 2 LSX, 3 LASX too */
void cpuinfo_init(void);
struct proc;
void fpu_reload(struct proc *p);        /* thread.c: p->arch.fp, changed, into the CPU */
void tlb_drop(uint64_t va);             /* vm.c: this CPU forgets va */
void boot_tables(void);                 /* setup.c: the device tree out of what the loader gave */
void ipi_handle(void);                  /* smp.c */
int eiointc_init(void);                 /* the interrupt controllers; -1: none known */
void eiointc_handle(void);
void eiointc_suspend(void);             /* hibernation: its state kept, all of it off */
void eiointc_resume(void);              /* and as it was, from nothing (on the boot CPU) */
void core_wake(uint64_t id, uint64_t entry);    /* smp.c: a core that waits in its firmware, or in hib_wait */
int machine_can_off(void);              /* setup.c */
void machine_off(void);                 /* (returns: it takes a moment, or did not) */
void irq_count(int line);               /* one of the CPU's own: for /proc/interrupts */
#endif
#endif
