/* Rainyday riscv64: control registers and the firmware's calls (SBI), for
   this directory. */
#ifndef RAINYDAY_ARCH_RISCV_H
#define RAINYDAY_ARCH_RISCV_H

#include <stdint.h>
#include "asm/trap.h"
#include "../common/common.h"

#define csr_read(r) ({ uint64_t v_; __asm__ volatile ("csrr %0, " #r : "=r"(v_) : : "memory"); v_; })
#define csr_write(r, v) ({ uint64_t v_ = (v); __asm__ volatile ("csrw " #r ", %0" : : "r"(v_) : "memory"); })
#define csr_set(r, v) ({ uint64_t v_ = (v); __asm__ volatile ("csrs " #r ", %0" : : "r"(v_) : "memory"); })
#define csr_clear(r, v) ({ uint64_t v_ = (v); __asm__ volatile ("csrc " #r ", %0" : : "r"(v_) : "memory"); })

static inline void fence(void) { __asm__ volatile ("fence" : : : "memory"); }
static inline void sfence_all(void) { __asm__ volatile ("sfence.vma" : : : "memory"); }
static inline void sfence_va(uint64_t va) { __asm__ volatile ("sfence.vma %0" : : "r"(va) : "memory"); }

/* The SBI (its specification 1.0 and up): extension, function, arguments;
   0 or a negative error (its value is not needed here) */
#define SBI_TIME   0x54494D45
#define SBI_IPI    0x735049
#define SBI_RFENCE 0x52464E43
#define SBI_HSM    0x48534D
#define SBI_SRST   0x53525354
static inline long sbi(uint64_t ext, uint64_t fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    register uint64_t a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c, a3 __asm__("a3") = d;
    register uint64_t a6 __asm__("a6") = fn, a7 __asm__("a7") = ext;
    __asm__ volatile ("ecall" : "+r"(a0), "+r"(a1) : "r"(a2), "r"(a3), "r"(a6), "r"(a7) : "memory");
    return (long)a0;
}

/* cpuinfo.c */
int isa_has(const char *ext);           /* the boot CPU has extension ext ("sstc"), by the device tree */
extern int has_pbmt, has_sstc, has_svvptc;
void isa_init(void);
struct proc;
void vector_load(struct proc *p);       /* thread.c: p->arch.v into the CPU, on for p */
long sys_hwprobe(struct trapframe *tf); /* riscv_hwprobe(2) */
void envcfg_init(void);                 /* this CPU: what programs may do to cache blocks */

/* plic.c */
int plic_init(void);                    /* the interrupt controller the device tree names; -1: none known */
void plic_handle(void);                 /* the interrupts pending, each to its handler */
void irq_count(int cause);              /* one of the CPU's own: for /proc/interrupts */

#endif
