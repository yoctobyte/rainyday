/* Rainyday armv6: the floating point unit's unfinished work (vfp11.c). */
#ifndef RAINYDAY_ARCH_ARMV6_VFP11_H
#define RAINYDAY_ARCH_ARMV6_VFP11_H

#include <stdint.h>

struct fpstate;
int vfp_do(struct fpstate *f, uint32_t insn);   /* one VFPv2 data instruction on f; -1: not one it knows */

int vfp11_ktest(void);

#endif
