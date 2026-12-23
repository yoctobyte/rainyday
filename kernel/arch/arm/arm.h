/* Rainyday arm: system registers (CP15) and barriers, for this directory. */
#ifndef RAINYDAY_ARCH_ARM_ARM_H
#define RAINYDAY_ARCH_ARM_ARM_H

#include <stdint.h>
#include "../common/common.h"
#include "../common/gic.h"

/* read_cp(op1, CRn, CRm, op2), write_cp(v, ...); 64-bit registers: op1, CRm */
#define read_cp(op1, n, m, op2) ({ uint32_t v_; \
    __asm__ volatile ("mrc p15, " #op1 ", %0, " #n ", " #m ", " #op2 : "=r"(v_)); v_; })
#define write_cp(v, op1, n, m, op2) ({ uint32_t v_ = (v); \
    __asm__ volatile ("mcr p15, " #op1 ", %0, " #n ", " #m ", " #op2 : : "r"(v_) : "memory"); })
#define read_cp64(op1, m) ({ uint32_t l_, h_; \
    __asm__ volatile ("mrrc p15, " #op1 ", %0, %1, " #m : "=r"(l_), "=r"(h_)); l_ | (uint64_t)h_ << 32; })
#define write_cp64(v, op1, m) ({ uint64_t v_ = (v); \
    __asm__ volatile ("mcrr p15, " #op1 ", %0, %1, " #m : : "r"((uint32_t)v_), "r"((uint32_t)(v_ >> 32)) : "memory"); })

static inline void isb(void) { __asm__ volatile ("isb" : : : "memory"); }
static inline void dsb_ish(void) { __asm__ volatile ("dsb ish" : : : "memory"); }
static inline void dsb_ishst(void) { __asm__ volatile ("dsb ishst" : : : "memory"); }
static inline void dsb_sy(void) { __asm__ volatile ("dsb sy" : : : "memory"); }

/* (a GICv3's ITS: not driven on 32 bits; its messages would come as these) */
#define LPI_FIRST 8192
#define NLPI      1
static inline int its_init(volatile uint8_t *redist, uint64_t redist_pa) { (void)redist; (void)redist_pa; return -1; }
static inline int its_map(uint32_t dev, int lpi, uint64_t *address, uint32_t *data)
{ (void)dev; (void)lpi; (void)address; (void)data; return -1; }
static inline void its_unmap(int lpi) { (void)lpi; }

/* setup.c */
long psci(uint32_t fn, uint32_t a, uint32_t b, uint32_t c);    /* -1 (not supported) without PSCI */
#define PSCI_CPU_ON     0x84000003u
#define PSCI_SYSTEM_OFF 0x84000008u
#define PSCI_SYSTEM_RESET 0x84000009u

/* signal.c */
struct trapframe;
long arm_sigreturn(struct trapframe *tf);

/* vm.c */
void vm_leave_idmap(void);              /* a CPU off boot.S's tables, once */

#endif
