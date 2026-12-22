/* Rainyday loongarch64: the floating-point or vector registers to and from a
   struct fpstate (asm/fpu.h): a1 = 1 f, 2 LSX, 3 LASX. */
#include "asm/fpu.h"
        .text
        .globl fpu_save, fpu_restore
#define ALL 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
fpu_save:
        li.w    $t0, 2
        beq     $a1, $t0, 2f
        bltu    $t0, $a1, 3f
        .irp    n, ALL
        fst.d   $f\n, $a0, 32 * \n
        .endr
        b       4f
2:      .irp    n, ALL
        vst     $vr\n, $a0, 32 * \n
        .endr
        b       4f
3:      .irp    n, ALL
        xvst    $xr\n, $a0, 32 * \n
        .endr
4:      .irp    n, 0,1,2,3,4,5,6,7
        movcf2gr $t0, $fcc\n
        st.b    $t0, $a0, FP_FCC + \n
        .endr
        movfcsr2gr $t0, $fcsr0
        st.w    $t0, $a0, FP_FCSR
        ret
fpu_restore:
        li.w    $t0, 2
        beq     $a1, $t0, 2f
        bltu    $t0, $a1, 3f
        .irp    n, ALL
        fld.d   $f\n, $a0, 32 * \n
        .endr
        b       4f
2:      .irp    n, ALL
        vld     $vr\n, $a0, 32 * \n
        .endr
        b       4f
3:      .irp    n, ALL
        xvld    $xr\n, $a0, 32 * \n
        .endr
4:      .irp    n, 0,1,2,3,4,5,6,7
        ld.bu   $t0, $a0, FP_FCC + \n
        movgr2cf $fcc\n, $t0
        .endr
        ld.w    $t0, $a0, FP_FCSR
        movgr2fcsr $fcsr0, $t0
        ret
