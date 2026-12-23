/* Rainyday armv6: what the shared assembler files do differently here. A
   program's pages are in domain 1, the kernel's in domain 0. In the kernel
   DACR gives no access to domain 1, so the kernel can neither read, write
   nor run a program's memory but in uaccess.S's copies: what PAN and PXN
   do on later CPUs. */
#ifndef RAINYDAY_ASM_INSN_H
#define RAINYDAY_ASM_INSN_H

#define DACR_KERNEL 1                   /* domain 0: as the entries say; the rest: none */
#define DACR_USER   5                   /* and domain 1 */

        .macro DMB_ISH                  /* (the register does not matter) */
        mcr     p15, 0, r0, c7, c10, 5
        .endm

        .macro USER_MEMORY_SHUT         /* on the way in: the state kept in the frame's first word (r4, r5 are free) */
        mrc     p15, 0, r4, c3, c0, 0
        mov     r5, #DACR_KERNEL
        str     r4, [sp]
        mcr     p15, 0, r5, c3, c0, 0
        mcr     p15, 0, r5, c7, c5, 4   /* (the prefetched instructions dropped) */
        .endm

        .macro USER_MEMORY_AS_IT_WAS    /* on the way back into the kernel */
        ldr     r0, [sp]
        mcr     p15, 0, r0, c3, c0, 0
        mcr     p15, 0, r0, c7, c5, 4
        .endm

        .macro USER_MEMORY_OPEN reg
        mov     \reg, #DACR_USER
        mcr     p15, 0, \reg, c3, c0, 0
        mcr     p15, 0, \reg, c7, c5, 4
        .endm

        .macro USER_MEMORY_CLOSE        /* (r3 is free) */
        mov     r3, #DACR_KERNEL
        mcr     p15, 0, r3, c3, c0, 0
        mcr     p15, 0, r3, c7, c5, 4
        .endm

#endif
