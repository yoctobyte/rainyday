/* Rainyday arm: the VFP and NEON registers to and from a struct fpstate
   (asm/fpu.h); D16-D31 only where the CPU has them (fpu_d32). */
        .syntax unified
        .arch   armv7-a
        .fpu    neon
        .arm
        .text
        .globl  fpu_save, fpu_restore
fpu_save:
        ldr     r1, =fpu_d32
        ldr     r1, [r1]
        vstmia  r0!, {d0-d15}
        cmp     r1, #0
        vstmiane r0, {d16-d31}
        vmrs    r2, fpscr
        str     r2, [r0, #128]
        bx      lr
fpu_restore:
        ldr     r1, =fpu_d32
        ldr     r1, [r1]
        vldmia  r0!, {d0-d15}
        cmp     r1, #0
        vldmiane r0, {d16-d31}
        ldr     r2, [r0, #128]
        vmsr    fpscr, r2
        bx      lr
        .ltorg
