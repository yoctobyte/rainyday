/* Rainyday aarch64: what arch/common/gic.c needs of the CPU: a GIC version
   3's CPU interface is in system registers. */
#ifndef RAINYDAY_ARCH_GIC_ARCH_H
#define RAINYDAY_ARCH_GIC_ARCH_H

#include "arm64.h"

static inline uint64_t gic_mpidr(void) { return read_sysreg(mpidr_el1) & 0xFF00FFFFFFUL; }  /* (without the flag bits: as the tree names it) */

static inline void gicc_on(void)
{
    write_sysreg(read_sysreg(s3_0_c12_c12_5) | 1, s3_0_c12_c12_5);     /* ICC_SRE_EL1: system registers */
    isb();
    write_sysreg(0xF0, s3_0_c4_c6_0);           /* ICC_PMR_EL1: every priority below */
    write_sysreg(0, s3_0_c12_c12_4);            /* ICC_CTLR_EL1: EOI drops and deactivates */
    write_sysreg(1, s3_0_c12_c12_7);            /* ICC_IGRPEN1_EL1 */
    isb();
}

static inline uint32_t gicc_ack(void) { return (uint32_t)read_sysreg(s3_0_c12_c12_0); }        /* ICC_IAR1_EL1 */
static inline void gicc_eoi(uint32_t iar) { write_sysreg(iar, s3_0_c12_c12_1); isb(); }         /* ICC_EOIR1_EL1 */
static inline void gicc_sgi(uint64_t v) { write_sysreg(v, s3_0_c12_c11_5); isb(); }             /* ICC_SGI1R_EL1 */

#endif
