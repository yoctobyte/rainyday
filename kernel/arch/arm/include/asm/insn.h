/* Rainyday arm: what the shared assembler files (entry.S, uaccess.S,
   kuser.S) do differently on ARMv6 (arch/armv6/include/asm/insn.h). There
   the kernel shuts a program's memory from itself outside uaccess.S;
   ARMv7 with LPAE has nothing for that. */
#ifndef RAINYDAY_ASM_INSN_H
#define RAINYDAY_ASM_INSN_H

        .macro DMB_ISH
        dmb     ish
        .endm
        .macro USER_MEMORY_SHUT         /* on the way in: the state kept in the frame */
        .endm
        .macro USER_MEMORY_AS_IT_WAS    /* on the way back into the kernel */
        .endm
        .macro USER_MEMORY_OPEN reg
        .endm
        .macro USER_MEMORY_CLOSE        /* (r3 is free) */
        .endm

#endif
