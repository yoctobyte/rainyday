/* Rainyday s390x: a program's floating-point and vector registers (asm/fpu.h),
   which the kernel itself never uses. (area, vectors: there are 32 of 128
   bits; else the sixteen of 64 bits, in the same places) */
#include "asm/fpu.h"
        .machine "z13"
        .text
        .globl fpu_save, fpu_restore
fpu_save:
        stfpc   FP_FPC(%r2)
        ltr     %r3, %r3
        jz      1f
        vstm    %v0, %v15, 0(%r2)
        vstm    %v16, %v31, 256(%r2)
        br      %r14
1:      .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        std     %f\n, \n * 16(%r2)
        .endr
        br      %r14
fpu_restore:
        lfpc    FP_FPC(%r2)
        ltr     %r3, %r3
        jz      1f
        vlm     %v0, %v15, 0(%r2)
        vlm     %v16, %v31, 256(%r2)
        br      %r14
1:      .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        ld      %f\n, \n * 16(%r2)
        .endr
        br      %r14
