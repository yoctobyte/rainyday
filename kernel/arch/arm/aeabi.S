/* Rainyday arm: the 64-bit divisions the compiler calls for (ARM's run-time
   ABI, IHI 0043: __aeabi_uldivmod, __aeabi_ldivmod: r0:r1 by r2:r3, the
   quotient in r0:r1, the remainder in r2:r3), over div.c's. A division by
   zero gives 0 and the dividend. */
        .syntax unified
        .arch   armv7-a
        .arm
        .text
        .globl  __aeabi_uldivmod, __aeabi_ldivmod
__aeabi_uldivmod:
        push    {r11, lr}
        sub     sp, sp, #16             /* the remainder, its address */
        add     r12, sp, #8
        str     r12, [sp]
        bl      arm_udivmod64
        ldrd    r2, r3, [sp, #8]
        add     sp, sp, #16
        pop     {r11, pc}
__aeabi_ldivmod:
        push    {r11, lr}
        sub     sp, sp, #16
        add     r12, sp, #8
        str     r12, [sp]
        bl      arm_sdivmod64
        ldrd    r2, r3, [sp, #8]
        add     sp, sp, #16
        pop     {r11, pc}
