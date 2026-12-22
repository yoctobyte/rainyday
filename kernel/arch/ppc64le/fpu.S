/* Rainyday ppc64le: the floating-point and vector registers to and from a
   struct fpstate (asm/fpu.h). The kernel has them off but here. */
#include "asm/fpu.h"
#include "asm/trap.h"
#include "ppc64.h"
        .machine "power9"
        .text
        .globl fpu_save, fpu_restore
.macro  UNITS_ON
        mfmsr   %r5
        ori     %r6, %r5, MSR_FP
        oris    %r6, %r6, (MSR_VEC | MSR_VSX) >> 16
        mtmsrd  %r6
        isync
.endm
fpu_save:
        UNITS_ON
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63
        stxv    \n, 16 * \n(%r3)
        .endr
        mffs    0
        stfd    0, FP_FPSCR(%r3)
        mfvscr  0
        stxv    32, FP_VSCR(%r3)
        lxv     0, 0(%r3)               /* (the program goes on with them) */
        lxv     32, 16 * 32(%r3)
        mfspr   %r6, SPR_VRSAVE
        std     %r6, FP_VRSAVE(%r3)
        mfspr   %r6, SPR_TAR
        std     %r6, FP_TAR(%r3)
        mfspr   %r6, SPR_DSCR
        std     %r6, FP_DSCR(%r3)
        mtmsrd  %r5
        isync
        blr
fpu_restore:
        UNITS_ON
        lfd     0, FP_FPSCR(%r3)
        mtfsf   0xFF, 0, 1, 0           /* (all of it) */
        lxv     32, FP_VSCR(%r3)
        mtvscr  0
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63
        lxv     \n, 16 * \n(%r3)
        .endr
        ld      %r6, FP_VRSAVE(%r3)
        mtspr   SPR_VRSAVE, %r6
        ld      %r6, FP_TAR(%r3)
        mtspr   SPR_TAR, %r6
        ld      %r6, FP_DSCR(%r3)
        mtspr   SPR_DSCR, %r6
        mtmsrd  %r5
        isync
        blr
