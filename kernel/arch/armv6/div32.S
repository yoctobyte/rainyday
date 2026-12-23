/* Rainyday armv6: 32-bit division, which the CPU has no instruction for (ARM's
   run-time ABI, IHI 0043): the quotient in r0, the remainder in r1; r2, r3
   and ip are free to use. A division by zero gives 0 and the dividend, as
   aeabi.S's 64-bit ones. */
        .syntax unified
        .arm
        .text
        .globl  __aeabi_uidiv, __aeabi_uidivmod, __aeabi_idiv, __aeabi_idivmod
__aeabi_uidiv:
__aeabi_uidivmod:
        mov     r2, r0                  /* what is left */
        mov     r0, #0
        cmp     r2, r1
        blo     3f                      /* (smaller: 0) */
        cmp     r1, #0
        beq     3f
        clz     r3, r1                  /* the divisor's highest bit under the dividend's */
        clz     ip, r2
        sub     ip, r3, ip
        lsl     r1, r1, ip
1:      cmp     r2, r1                  /* a bit of the quotient a turn */
        subhs   r2, r2, r1
        adc     r0, r0, r0              /* (C: it went) */
        lsr     r1, r1, #1
        subs    ip, ip, #1
        bpl     1b
3:      mov     r1, r2
        bx      lr

__aeabi_idiv:
__aeabi_idivmod:                        /* towards zero; the remainder with the dividend's sign */
        push    {r4, lr}
        eor     r4, r0, r1              /* bit 31: the quotient's sign */
        bic     r4, r4, #1
        orr     r4, r4, r0, lsr #31     /* bit 0: the dividend's */
        cmp     r0, #0
        rsblt   r0, r0, #0
        cmp     r1, #0
        rsblt   r1, r1, #0
        bl      __aeabi_uidivmod
        cmp     r4, #0
        rsblt   r0, r0, #0
        tst     r4, #1
        rsbne   r1, r1, #0
        pop     {r4, pc}
