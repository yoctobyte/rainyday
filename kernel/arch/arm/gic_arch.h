/* Rainyday arm: what arch/common/gic.c needs of the CPU: a GIC version 3's
   CPU interface is in system registers (an ARMv8 CPU in its 32-bit state). */
#ifndef RAINYDAY_ARCH_GIC_ARCH_H
#define RAINYDAY_ARCH_GIC_ARCH_H

#include "arm.h"

static inline uint64_t gic_mpidr(void) { return read_cp(0, c0, c0, 5) & 0xFFFFFF; }

static inline void gicc_on(void)
{
    write_cp(read_cp(0, c12, c12, 5) | 1, 0, c12, c12, 5);      /* ICC_SRE: system registers */
    isb();
    write_cp(0xF0, 0, c4, c6, 0);               /* ICC_PMR: every priority below */
    write_cp(0, 0, c12, c12, 4);                /* ICC_CTLR: EOI drops and deactivates */
    write_cp(1, 0, c12, c12, 7);                /* ICC_IGRPEN1 */
    isb();
}

static inline uint32_t gicc_ack(void) { return read_cp(0, c12, c12, 0); }       /* ICC_IAR1 */
static inline void gicc_eoi(uint32_t iar) { write_cp(iar, 0, c12, c12, 1); isb(); }     /* ICC_EOIR1 */
static inline void gicc_sgi(uint64_t v) { write_cp64(v, 0, c12); isb(); }       /* ICC_SGI1R */

#endif
