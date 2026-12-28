/* Rainyday: smccc-shim.S's SYSTEM_SUSPEND for ARMv7 (tools/suspendtest.sh):
   a stand-in for a firmware that has it, which QEMU's has not. A raw image for
   -machine virt,virtualization=on: started in hypervisor mode it stays there,
   starts the kernel that follows it (64 KiB on) in supervisor mode, and gets
   the kernel's SMCs (HCR.TSC). It answers PSCI's SYSTEM_SUSPEND itself, sees to
   it that the other CPUs start by way of here, and passes the rest on to QEMU.
   Asleep it waits for an interrupt that the controller lets through; then the
   kernel starts again where it asked, with what a machine loses by then
   overwritten: this CPU's registers, the interrupt controller, the serial
   port's setup. */
        .syntax unified
        .arch   armv7-a
        .arch_extension virt
        .arch_extension sec
        .fpu    neon
        .arm
        .text
        .globl  _start
_start: cpsid   aif
        mov     r9, r2                  /* the device tree */
        /* the RAM's last 2 MiB for itself (off the tree's memory node: its reg,
           big-endian, QEMU's base 1 GiB, then the size), and this copied there */
        ldr     r3, [r2, #4]
        rev     r3, r3
        add     r3, r3, r2
        ldr     r4, =0x40000000
1:      ldr     r5, [r2]
        ldr     r6, [r2, #4]
        rev     r6, r6
        cmp     r5, #0
        cmpeq   r6, r4
        beq     2f
        add     r2, r2, #4
        cmp     r2, r3
        blo     1b
        b       .
2:      ldr     r5, [r2, #12]           /* (less than 2 GiB) */
        rev     r5, r5
        sub     r5, r5, #0x200000
        add     r7, r4, r5
        rev     r5, r5
        str     r5, [r2, #12]
        adr     r1, _start
        add     r8, r1, #0x10000        /* the kernel */
        mov     r2, r7
        mov     r3, #0x2000
3:      ldm     r1!, {r4, r5, r6, r10}
        stm     r2!, {r4, r5, r6, r10}
        subs    r3, r3, #16
        bne     3b
        dsb
        mcr     p15, 0, r3, c7, c5, 0
        dsb
        isb
        ldr     r1, =to_svc - _start
        add     r1, r1, r7
        mov     r0, #0
        bx      r1
        .ltorg

/* another CPU, which the kernel started by CPU_ON: r0 its number */
second: cpsid   aif
        adr     r1, starts
        add     r1, r1, r0, lsl #3
        ldm     r1, {r8, r9}
/* r8 the kernel's address, r9 for its r0 and r2, r0 this CPU's number */
to_svc: adr     r1, stacks
        add     r1, r1, r0, lsl #8
        add     sp, r1, #256
        adr     r1, vectors
        mcr     p15, 4, r1, c12, c0, 0  /* HVBAR */
        mov     r1, #1 << 19
        mcr     p15, 4, r1, c1, c1, 0   /* HCR: TSC */
        mrc     p15, 4, r1, c14, c1, 0
        orr     r1, r1, #3
        mcr     p15, 4, r1, c14, c1, 0  /* CNTHCTL */
        mov     r1, #0
        mcrr    p15, 4, r1, r1, c14     /* CNTVOFF */
        mcr     p15, 4, r1, c1, c1, 2   /* HCPTR */
        mcr     p15, 4, r1, c1, c1, 3   /* HSTR */
        mrc     p15, 0, r1, c0, c0, 0
        mcr     p15, 4, r1, c0, c0, 0   /* VPIDR */
        mrc     p15, 0, r1, c0, c0, 5
        mcr     p15, 4, r1, c0, c0, 5   /* VMPIDR */
        mrc     p15, 0, r1, c0, c1, 1   /* ID_PFR1: a GICv3's system registers */
        lsrs    r1, r1, #28
        beq     1f
        mrc     p15, 4, r1, c12, c9, 5
        orr     r1, r1, #9
        mcr     p15, 4, r1, c12, c9, 5  /* ICC_HSRE */
        isb
1:      ldr     r1, =0x00C50078
        mcr     p15, 0, r1, c1, c0, 0
        mov     r1, #0x1D3
        msr     spsr_hyp, r1
        msr     elr_hyp, r8
        mov     r0, r9
        mov     r1, #0
        mov     r2, r9
        isb
        eret
        .ltorg

        .balign 32
vectors:
        b       .
        b       .
        b       .
        b       .
        b       .
        b       trap                    /* (from supervisor mode) */
        b       .
        b       .

trap:   push    {r4, r5, r6, r7}        /* (lr is the kernel's own) */
        mrc     p15, 4, r12, c5, c2, 0  /* HSR */
        lsr     r12, r12, #26
        cmp     r12, #0x13              /* SMC */
        bne     .
        mrs     r12, elr_hyp            /* (trapped, so not stepped over) */
        add     r12, r12, #4
        msr     elr_hyp, r12
        ldr     r12, =0x8400000E
        cmp     r0, r12
        beq     sleep
        ldr     r4, =0x8400000A         /* PSCI_FEATURES: of it */
        cmp     r0, r4
        cmpeq   r1, r12
        moveq   r0, #0
        beq     back
        ldr     r4, =0x84000003         /* CPU_ON: where to and its r0 kept, and by way of here */
        cmp     r0, r4
        bne     1f
        and     r4, r1, #7
        adr     r5, starts
        add     r5, r5, r4, lsl #3
        stm     r5, {r2, r3}
        dsb
        adr     r2, second
        mov     r3, r4
1:      smc     #0
back:   pop     {r4, r5, r6, r7}
        eret

        .macro  SAY c
        ldr     r0, =0x09000000
        mov     r1, #\c
        str     r1, [r0]
        .endm
sleep:  mov     r8, r1                  /* where to, and its r0 */
        mov     r9, r2
        mov     r7, #1                  /* the others (QEMU's CPUs 1 to 7) */
1:      ldr     r0, =0x84000004         /* AFFINITY_INFO */
        mov     r1, r7
        mov     r2, #0
        smc     #0
        cmp     r0, #0                  /* (1 off; less than 0: there is none) */
        bne     2f
        SAY     '!'
        b       .                       /* (r8 and r9 are gone: the test sees it hang) */
2:      add     r7, r7, #1
        cmp     r7, #8
        blo     1b
        SAY     'S'
        SAY     '\n'
3:      wfi
        mrc     p15, 0, r0, c12, c1, 0  /* ISR */
        tst     r0, #0x80
        beq     3b
        SAY     's'
        SAY     '\n'
        /* the interrupt controller: all of it off, no priorities, no targets */
        ldr     r1, =0x08000000
        mov     r0, #0
        mvn     r2, #0
        str     r0, [r1]
        mov     r3, #0
4:      add     r4, r1, r3, lsl #2
        str     r0, [r4, #0x400]
        str     r0, [r4, #0x800]
        cmp     r3, #9
        strlo   r2, [r4, #0x180]
        cmp     r3, #18
        strlo   r0, [r4, #0xC00]
        add     r3, r3, #1
        cmp     r3, #72
        blo     4b
        mrc     p15, 0, r3, c0, c1, 1
        lsrs    r3, r3, #28
        addeq   r4, r1, #0x10000        /* version 2: the CPU interface */
        streq   r0, [r4]
        streq   r0, [r4, #4]
        addne   r4, r1, #0xB0000        /* 3: CPU 0's own part */
        strne   r2, [r4, #0x180]
        ldr     r1, =0x09000000         /* the serial port: no interrupts */
        str     r0, [r1, #0x38]
        /* the CPU */
        ldr     r1, =0x00C50078
        mcr     p15, 0, r1, c1, c0, 0
        ldr     r1, =0xDEADBEEF
        mov     r2, r1
        mcrr    p15, 0, r1, r2, c2      /* (TTBR0, TTBR1: LPAE's) */
        mcrr    p15, 1, r1, r2, c2
        mcr     p15, 0, r0, c2, c0, 2   /* TTBCR */
        mcr     p15, 0, r0, c10, c2, 0  /* MAIR0, 1 */
        mcr     p15, 0, r0, c10, c2, 1
        mcr     p15, 0, r0, c12, c0, 0  /* VBAR */
        mcr     p15, 0, r1, c13, c0, 1  /* CONTEXTIDR, and the three thread registers */
        mcr     p15, 0, r1, c13, c0, 2
        mcr     p15, 0, r1, c13, c0, 3
        mcr     p15, 0, r1, c13, c0, 4
        mcr     p15, 0, r0, c14, c1, 0  /* CNTKCTL; the timers off */
        mcr     p15, 0, r0, c14, c2, 1
        mcr     p15, 0, r0, c14, c3, 1
        mrc     p15, 0, r3, c1, c0, 2
        orr     r3, r3, #0xF << 20
        mcr     p15, 0, r3, c1, c0, 2
        isb
        mov     r3, #1 << 30
        vmsr    fpexc, r3
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
        vdup.32 q\n, r1
        .endr
        vmsr    fpscr, r0
        vmsr    fpexc, r0
        mcr     p15, 0, r0, c1, c0, 2   /* CPACR */
        msr     sp_usr, r1
        msr     sp_svc, r1
        msr     lr_svc, r1
        msr     spsr_svc, r1
        msr     sp_irq, r1
        msr     lr_irq, r1
        msr     sp_abt, r1
        msr     lr_abt, r1
        msr     sp_und, r1
        msr     lr_und, r1
        dsb
        mcr     p15, 4, r0, c8, c7, 4   /* TLBIALLNSNH */
        mcr     p15, 0, r0, c7, c5, 0
        dsb
        isb
        msr     elr_hyp, r8
        mov     r1, #0x1D3
        msr     spsr_hyp, r1
        pop     {r4, r5, r6, r7}
        mov     r0, r9
        ldr     r1, =0xDEADBEEF
        .irp    n, 2,3,4,5,6,7,8,9,10,11,12,14
        mov     r\n, r1
        .endr
        eret
        .ltorg
        .balign 8
starts: .skip   8 * 8
stacks: .skip   8 * 256
