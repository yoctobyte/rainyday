/* Rainyday aarch64: system registers and barriers, for this directory. */
#ifndef RAINYDAY_ARCH_AARCH64_ARM64_H
#define RAINYDAY_ARCH_AARCH64_ARM64_H

#include <stdint.h>
#include "../common/common.h"
#include "../common/gic.h"

#define read_sysreg(r) ({ uint64_t v_; __asm__ volatile ("mrs %0, " #r : "=r"(v_)); v_; })
#define write_sysreg(v, r) ({ uint64_t v_ = (v); __asm__ volatile ("msr " #r ", %0" : : "r"(v_) : "memory"); })

static inline void isb(void) { __asm__ volatile ("isb" : : : "memory"); }
static inline void dsb_ish(void) { __asm__ volatile ("dsb ish" : : : "memory"); }
static inline void dsb_ishst(void) { __asm__ volatile ("dsb ishst" : : : "memory"); }
static inline void dsb_sy(void) { __asm__ volatile ("dsb sy" : : : "memory"); }

/* out to memory, for what does not snoop the caches; and forgotten, to read
   what such a one wrote */
#define DC_LINES(op, p, n) do { \
    uint64_t line_ = 4UL << (read_sysreg(ctr_el0) >> 16 & 0xF); \
    for (uint64_t a_ = (uint64_t)(p) & ~(line_ - 1), e_ = (uint64_t)(p) + (n); a_ < e_; a_ += line_) \
        __asm__ volatile ("dc " op ", %0" : : "r"(a_) : "memory"); \
    dsb_sy(); } while (0)
static inline void dc_clean(const void *p, uint64_t n) { DC_LINES("cvac", p, n); }
static inline void dc_drop(const void *p, uint64_t n) { DC_LINES("ivac", p, n); }

/* the 4-bit field of an ID register at bit b */
#define ID_FIELD(r, b) ((read_sysreg(r) >> (b)) & 0xF)

extern int boot_el2;                    /* boot.S */
long hyp_call_el1(long what, uint64_t a, uint64_t b, uint64_t c);       /* hyp.S, then (kvm_hyp.h) */
extern int cpu_has_pan;                 /* cpu.c */

/* its.c: message interrupts of a GICv3 */
#define LPI_FIRST 8192
#define NLPI      64
int its_init(volatile uint8_t *redist, uint64_t redist_pa);
int its_map(uint32_t dev, int lpi, uint64_t *address, uint32_t *data);
void its_unmap(int lpi);
uint64_t its_doorbell(void);            /* where devices write */
int its_stop(void);                     /* no more message interrupts, nor writes to memory; -1: it goes on */
void its_resume(void);                  /* again as they were, after its_stop or a reset */

/* setup.c */
long psci(uint32_t fn, uint64_t a, uint64_t b, uint64_t c);    /* -1 (not supported) without PSCI */
#define PSCI_CPU_OFF    0x84000002u
#define PSCI_CPU_ON     0xC4000003u
#define PSCI_AFFINITY_INFO 0xC4000004u      /* 0 on, 1 off, 2 on its way */
#define PSCI_SYSTEM_OFF 0x84000008u
#define PSCI_SYSTEM_RESET 0x84000009u
#define PSCI_FEATURES   0x8400000Au
#define PSCI_SYSTEM_SUSPEND 0xC400000Eu
/* the SMC Calling Convention's own calls (ARM DEN 0028), made the same way */
#define SMCCC_VERSION   0x80000000u
#define SMCCC_FEATURES  0x80000001u
#define SMCCC_WORKAROUND_1 0x80008000u  /* forget the branch predictions */

#define SMCCC_WORKAROUND_3 0x80003FFFu  /* and the branch history */

/* The CPUs' flaws (0163): each says its own (cpuinfo.c), as a chip may have
   two kinds. What any of them has: */
#define FLAW_MELTDOWN   1
#define FLAW_V2_OPEN    2               /* Spectre v2, nothing done */
#define FLAW_V2_CALL    4               /* the firmware's call at each change of program */
#define FLAW_BHB_OPEN   8               /* its branch history kind: nothing done */
#define FLAW_BHB_DONE   16              /* cleared on each entry from a program (entry.S) */
#define FLAW_SSB        32
extern int cpu_flaws;
void cpu_flaws_here(void);              /* on each CPU (cpu_init) */
void cpu_flaws_say(void);               /* once all have */

/* bhb_clear, how entry.S clears the history: that many branches in the low
   bits, and these */
#define BHB_INSN        0x40            /* CLRBHB */
#define BHB_SMC         0x80            /* SMCCC_WORKAROUND_3, by SMC or HVC */
#define BHB_HVC         0x100
extern uint32_t bhb_clear;
int psci_is_hvc(void);                  /* setup.c */

/* vm.c */
int cpu_pti_wanted(void);               /* cpu.c */
extern int kpti_on;                     /* a program runs without the kernel's tables (entry.S) */
int vm_image_wx_ok(void);               /* ktest=imagewx */
void vm_leave_idmap(void);              /* a CPU off boot.S's tables, once */

#endif
