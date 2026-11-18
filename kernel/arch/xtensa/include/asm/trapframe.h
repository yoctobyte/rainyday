/* Rainyday Xtensa: struct trapframe's offsets and the PS bits, for entry
   code (trap.h's struct; start.c checks they agree). #defines only. */
#ifndef RAINYDAY_ASM_TRAPFRAME_H
#define RAINYDAY_ASM_TRAPFRAME_H

#define TF_PC           0
#define TF_PS           4
#define TF_SAR          8
#define TF_EXCCAUSE     12
#define TF_EXCVADDR     16
#define TF_LBEG         20
#define TF_LEND         24
#define TF_LCOUNT       28
#define TF_A            32              /* a0..a15 */
#define TF_VECTOR       96
#define TF_SIZE         112
#define TF_FRAME        (TF_SIZE + 16)  /* and the caller's save area above it */

#define PS_INTLEVEL(l)  (l)
#define PS_EXCM         (1 << 4)
#define PS_UM           (1 << 5)
#define PS_CALLINC(n)   ((n) << 16)
#define PS_WOE          (1 << 18)
#define PS_INTLEVEL_KERNEL 3            /* XCHAL_EXCM_LEVEL: what the kernel masks */

#define EXCCAUSE_SYSCALL 1
#define EXCCAUSE_LEVEL1  4
#define EXCCAUSE_ALLOCA  5          /* MOVSP with its caller's frame not in the register file */

#endif
