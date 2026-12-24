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

/* the 4-bit field of an ID register at bit b */
#define ID_FIELD(r, b) ((read_sysreg(r) >> (b)) & 0xF)

extern int cpu_has_pan;                 /* cpu.c */

/* its.c: message interrupts of a GICv3 */
#define LPI_FIRST 8192
#define NLPI      64
int its_init(volatile uint8_t *redist, uint64_t redist_pa);
int its_map(uint32_t dev, int lpi, uint64_t *address, uint32_t *data);
void its_unmap(int lpi);

/* setup.c */
long psci(uint32_t fn, uint64_t a, uint64_t b, uint64_t c);    /* -1 (not supported) without PSCI */
#define PSCI_CPU_ON     0xC4000003u
#define PSCI_SYSTEM_OFF 0x84000008u
#define PSCI_SYSTEM_RESET 0x84000009u
#define PSCI_FEATURES   0x8400000Au
/* the SMC Calling Convention's own calls (ARM DEN 0028), made the same way */
#define SMCCC_VERSION   0x80000000u
#define SMCCC_FEATURES  0x80000001u
#define SMCCC_WORKAROUND_1 0x80008000u  /* forget the branch predictions */

void cpu_v2_init(void);                 /* cpu.c: Spectre v2 */
extern int cpu_v2;                      /* what is done: 0 nothing, 1 the firmware's call, 2 not needed, says the firmware */

/* vm.c */
int cpu_pti_wanted(void);               /* cpu.c */
extern int kpti_on;                     /* a program runs without the kernel's tables (entry.S) */
int vm_image_wx_ok(void);               /* ktest=imagewx */
void vm_leave_idmap(void);              /* a CPU off boot.S's tables, once */

#endif
