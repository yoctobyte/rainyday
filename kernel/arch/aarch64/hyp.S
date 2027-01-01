/*
 * Rainyday aarch64: what stays at EL2 when the machine was entered there
 * (boot.S to_el1): the switch between the kernel (at EL1) and a guest of
 * /dev/kvm (kvm.c). The kernel calls it by HVC (kvm_hyp.h); a guest leaves
 * by a trap, a fault of its second translation stage or an interrupt.
 * It runs at physical addresses, first with EL2's MMU off, then (HYP_INIT)
 * with tables that map nothing but this code and the vCPUs' pages, each at
 * its physical address. Interrupts stay masked here.
 */
#include "kvm_hyp.h"

#define SCTLR_EL2_ON 0x30C5183D         /* the RES1 bits; M, C, SA, I */

        .macro EL1_REGS op, base
        \op     sctlr_el1, cpacr_el1, \base, 0
        \op     ttbr0_el1, ttbr1_el1, \base, 16
        \op     tcr_el1, esr_el1, \base, 32
        \op     afsr0_el1, afsr1_el1, \base, 48
        \op     far_el1, mair_el1, \base, 64
        \op     vbar_el1, contextidr_el1, \base, 80
        \op     amair_el1, cntkctl_el1, \base, 96
        \op     par_el1, tpidr_el1, \base, 112
        \op     tpidr_el0, tpidrro_el0, \base, 128
        \op     sp_el1, elr_el1, \base, 144
        \op     spsr_el1, mdscr_el1, \base, 160
        \op     csselr_el1, sp_el0, \base, 176
        .endm
        .macro SAVE a, b, base, off
        mrs     x4, \a
        mrs     x5, \b
        stp     x4, x5, [\base, #\off]
        .endm
        .macro LOAD a, b, base, off
        ldp     x4, x5, [\base, #\off]
        msr     \a, x4
        msr     \b, x5
        .endm

        .text
        .balign 4096
        .globl  hyp_start, hyp_end, hyp_vectors
hyp_start:

/* while the kernel runs: its calls only */
        .balign 2048
hyp_vectors:
        .rept   8
        .balign 128
        b       .                       /* (EL2's own faults: none are survived) */
        .endr
        .balign 128
        b       hyp_call
        .rept   7
        .balign 128
        eret
        .endr

/* while a guest does */
        .macro OUT code
        .balign 128
        stp     x0, x1, [sp, #-16]!
        mov     x1, #\code
        b       guest_out
        .endm
        .balign 2048
guest_vectors:
        .rept   8
        .balign 128
        b       .
        .endr
        OUT     HYP_SYNC
        OUT     HYP_IRQ
        OUT     HYP_IRQ
        OUT     HYP_SERROR
        OUT     HYP_SYNC                /* (32-bit programs: HCR_EL2.RW keeps EL1 64-bit) */
        OUT     HYP_IRQ
        OUT     HYP_IRQ
        OUT     HYP_SERROR
        .balign 128

hyp_call:
        cmp     x0, #HYP_RUN
        b.eq    run
        cmp     x0, #HYP_INIT
        b.eq    init
        cmp     x0, #HYP_TLBI
        b.eq    tlbi
        cmp     x0, #HYP_OFF
        b.eq    off
        mov     x0, #-1                 /* (not supported, as PSCI says it) */
        eret

init:
        msr     ttbr0_el2, x1
        msr     tcr_el2, x2
        msr     mair_el2, x3
        isb
        tlbi    alle2
        dsb     nsh
        ic      iallu
        dsb     nsh
        isb
        movz    x4, #(SCTLR_EL2_ON & 0xFFFF)    /* (no literal: the MMU is off, the caches with it) */
        movk    x4, #(SCTLR_EL2_ON >> 16), lsl #16
        msr     sctlr_el2, x4
        isb
        mrs     x4, id_aa64pfr0_el1
        ubfx    x0, x4, #24, #4
        cbz     x0, 1f                  /* (no GICv3 registers: 0) */
        mrs     x0, s3_4_c12_c11_1      /* ICH_VTR_EL2 */
1:      eret

off:
        movz    x4, #0x0830             /* (boot.S's) */
        movk    x4, #0x30C5, lsl #16
        msr     sctlr_el2, x4
        isb
        tlbi    alle2
        dsb     nsh
        isb
        mov     x0, xzr
        eret

tlbi:
        dsb     ish
        mrs     x2, vttbr_el2
        msr     vttbr_el2, x1
        isb
        tlbi    vmalls12e1is
        dsb     ish
        isb
        msr     vttbr_el2, x2
        isb
        mov     x0, xzr
        eret

run:
        mrs     x2, sctlr_el2
        tbnz    x2, #0, 1f
        mov     x0, #HYP_COLD
        eret
1:      add     x3, x1, #HC_HOST
        stp     x19, x20, [x3, #0]
        stp     x21, x22, [x3, #16]
        stp     x23, x24, [x3, #32]
        stp     x25, x26, [x3, #48]
        stp     x27, x28, [x3, #64]
        stp     x29, x30, [x3, #80]
        SAVE    elr_el2, spsr_el2, x3, 96
        SAVE    hcr_el2, mdcr_el2, x3, 112
        add     x3, x1, #HC_HSYS
        EL1_REGS SAVE, x3
        add     x3, x1, #HC_SYS
        EL1_REGS LOAD, x3

        ldp     x4, x5, [x1, #HC_VTTBR]
        msr     vttbr_el2, x4
        msr     vtcr_el2, x5
        ldp     x4, x5, [x1, #HC_HCR]
        msr     hcr_el2, x4
        msr     mdcr_el2, x5
        ldp     x4, x5, [x1, #HC_VMPIDR]
        msr     vmpidr_el2, x4
        msr     cntvoff_el2, x5
        ldp     x4, x5, [x1, #HC_CNTV_CTL]
        msr     cntv_cval_el0, x5
        isb
        msr     cntv_ctl_el0, x4
        mrs     x4, cnthctl_el2         /* the physical counter: its own to read, the timer not */
        orr     x4, x4, #1
        bic     x4, x4, #2
        msr     cnthctl_el2, x4

        /* the interrupts it is given (GICv3: ICH_VMCR, ICH_AP1R<n>, ICH_LR<n>, ICH_HCR; a
           GICv2's are memory, written before: vgic.c) */
        ldr     x5, [x1, #HC_NAP]
        cbz     x5, lr_loaded
        ldr     x4, [x1, #HC_ICH_VMCR]
        msr     s3_4_c12_c11_7, x4
        ldp     x6, x7, [x1, #HC_AP1R]
        ldp     x8, x9, [x1, #HC_AP1R + 16]
        msr     s3_4_c12_c9_0, x6
        cmp     x5, #2
        b.lo    2f
        msr     s3_4_c12_c9_1, x7
        b.eq    2f
        msr     s3_4_c12_c9_2, x8
        msr     s3_4_c12_c9_3, x9
2:      ldr     x5, [x1, #HC_NLR]
        adr     x6, lr_load
        mov     x7, #16
        sub     x7, x7, x5
        lsl     x7, x7, #3      /* (two instructions each, from the last there is) */
        add     x6, x6, x7
        add     x3, x1, #HC_LR
        br      x6
lr_load:
        ldr     x4, [x3, #120]
        msr     s3_4_c12_c13_7, x4
        ldr     x4, [x3, #112]
        msr     s3_4_c12_c13_6, x4
        ldr     x4, [x3, #104]
        msr     s3_4_c12_c13_5, x4
        ldr     x4, [x3, #96]
        msr     s3_4_c12_c13_4, x4
        ldr     x4, [x3, #88]
        msr     s3_4_c12_c13_3, x4
        ldr     x4, [x3, #80]
        msr     s3_4_c12_c13_2, x4
        ldr     x4, [x3, #72]
        msr     s3_4_c12_c13_1, x4
        ldr     x4, [x3, #64]
        msr     s3_4_c12_c13_0, x4
        ldr     x4, [x3, #56]
        msr     s3_4_c12_c12_7, x4
        ldr     x4, [x3, #48]
        msr     s3_4_c12_c12_6, x4
        ldr     x4, [x3, #40]
        msr     s3_4_c12_c12_5, x4
        ldr     x4, [x3, #32]
        msr     s3_4_c12_c12_4, x4
        ldr     x4, [x3, #24]
        msr     s3_4_c12_c12_3, x4
        ldr     x4, [x3, #16]
        msr     s3_4_c12_c12_2, x4
        ldr     x4, [x3, #8]
        msr     s3_4_c12_c12_1, x4
        ldr     x4, [x3, #0]
        msr     s3_4_c12_c12_0, x4
        ldr     x4, [x1, #HC_ICH_HCR]
        msr     s3_4_c12_c11_0, x4
lr_loaded:

        adr     x4, guest_vectors
        msr     vbar_el2, x4
        msr     tpidr_el2, x1
        add     x4, x1, #4096
        mov     sp, x4
        ldp     x4, x5, [x1, #HC_PC]
        msr     elr_el2, x4
        msr     spsr_el2, x5
        isb
        ldp     x2, x3, [x1, #16]
        ldp     x4, x5, [x1, #32]
        ldp     x6, x7, [x1, #48]
        ldp     x8, x9, [x1, #64]
        ldp     x10, x11, [x1, #80]
        ldp     x12, x13, [x1, #96]
        ldp     x14, x15, [x1, #112]
        ldp     x16, x17, [x1, #128]
        ldp     x18, x19, [x1, #144]
        ldp     x20, x21, [x1, #160]
        ldp     x22, x23, [x1, #176]
        ldp     x24, x25, [x1, #192]
        ldp     x26, x27, [x1, #208]
        ldp     x28, x29, [x1, #224]
        ldr     x30, [x1, #240]
        ldp     x0, x1, [x1]
        eret
        dsb     nsh                     /* (no speculation past the ERET) */
        isb

/* x1 why; the guest's x0 and x1 on the stack */
guest_out:
        mrs     x0, tpidr_el2
        str     x1, [x0, #HC_CODE]
        stp     x2, x3, [x0, #16]
        ldp     x2, x3, [sp], #16
        stp     x2, x3, [x0]
        stp     x4, x5, [x0, #32]
        stp     x6, x7, [x0, #48]
        stp     x8, x9, [x0, #64]
        stp     x10, x11, [x0, #80]
        stp     x12, x13, [x0, #96]
        stp     x14, x15, [x0, #112]
        stp     x16, x17, [x0, #128]
        stp     x18, x19, [x0, #144]
        stp     x20, x21, [x0, #160]
        stp     x22, x23, [x0, #176]
        stp     x24, x25, [x0, #192]
        stp     x26, x27, [x0, #208]
        stp     x28, x29, [x0, #224]
        str     x30, [x0, #240]
        mov     x1, x0
        mrs     x4, elr_el2
        mrs     x5, spsr_el2
        stp     x4, x5, [x1, #HC_PC]
        mrs     x19, esr_el2
        mrs     x20, far_el2
        mrs     x21, s3_4_c6_c0_4       /* HPFAR_EL2 (by its number: pxx does not know the name) */
        add     x3, x1, #HC_SYS
        EL1_REGS SAVE, x3

        /* a second-stage permission fault leaves no address of the guest's
           in HPFAR (unless a table walk took it): the first stage asked */
        ubfx    x4, x19, #26, #6
        bic     x4, x4, #4              /* (0x20, 0x24: an instruction's, data's) */
        cmp     x4, #0x20
        b.ne    3f
        tbnz    x19, #7, 3f             /* S1PTW */
        and     x4, x19, #0x3C
        cmp     x4, #0x0C
        b.ne    3f
        at      s1e1r, x20
        isb
        mrs     x4, par_el1
        tbnz    x4, #0, 3f
        ubfx    x4, x4, #12, #40
        lsl     x21, x4, #4
3:      stp     x19, x20, [x1, #HC_ESR]
        str     x21, [x1, #HC_HPFAR]

        mrs     x4, cntv_ctl_el0
        mrs     x5, cntv_cval_el0
        stp     x4, x5, [x1, #HC_CNTV_CTL]
        msr     cntv_ctl_el0, xzr
        isb
        msr     cntvoff_el2, xzr
        mrs     x4, cnthctl_el2
        orr     x4, x4, #3
        msr     cnthctl_el2, x4

        dsb     sy
        ldr     x5, [x1, #HC_NAP]
        cbz     x5, lr_saved
        mrs     x4, s3_4_c12_c11_2      /* ICH_MISR */
        str     x4, [x1, #HC_MISR]
        mrs     x4, s3_4_c12_c11_7
        str     x4, [x1, #HC_ICH_VMCR]
        mrs     x6, s3_4_c12_c9_0
        str     x6, [x1, #HC_AP1R]
        cmp     x5, #2
        b.lo    4f
        mrs     x6, s3_4_c12_c9_1
        str     x6, [x1, #HC_AP1R + 8]
        b.eq    4f
        mrs     x6, s3_4_c12_c9_2
        str     x6, [x1, #HC_AP1R + 16]
        mrs     x6, s3_4_c12_c9_3
        str     x6, [x1, #HC_AP1R + 24]
4:      ldr     x5, [x1, #HC_NLR]
        adr     x6, lr_save
        mov     x7, #16
        sub     x7, x7, x5
        lsl     x7, x7, #3
        add     x6, x6, x7
        add     x3, x1, #HC_LR
        br      x6
lr_save:
        mrs     x4, s3_4_c12_c13_7
        str     x4, [x3, #120]
        mrs     x4, s3_4_c12_c13_6
        str     x4, [x3, #112]
        mrs     x4, s3_4_c12_c13_5
        str     x4, [x3, #104]
        mrs     x4, s3_4_c12_c13_4
        str     x4, [x3, #96]
        mrs     x4, s3_4_c12_c13_3
        str     x4, [x3, #88]
        mrs     x4, s3_4_c12_c13_2
        str     x4, [x3, #80]
        mrs     x4, s3_4_c12_c13_1
        str     x4, [x3, #72]
        mrs     x4, s3_4_c12_c13_0
        str     x4, [x3, #64]
        mrs     x4, s3_4_c12_c12_7
        str     x4, [x3, #56]
        mrs     x4, s3_4_c12_c12_6
        str     x4, [x3, #48]
        mrs     x4, s3_4_c12_c12_5
        str     x4, [x3, #40]
        mrs     x4, s3_4_c12_c12_4
        str     x4, [x3, #32]
        mrs     x4, s3_4_c12_c12_3
        str     x4, [x3, #24]
        mrs     x4, s3_4_c12_c12_2
        str     x4, [x3, #16]
        mrs     x4, s3_4_c12_c12_1
        str     x4, [x3, #8]
        mrs     x4, s3_4_c12_c12_0
        str     x4, [x3, #0]
        msr     s3_4_c12_c11_0, xzr
lr_saved:

        msr     vttbr_el2, xzr
        mrs     x4, midr_el1
        mrs     x5, mpidr_el1
        msr     vmpidr_el2, x5          /* (at EL2 these two read the CPU's own) */
        msr     vpidr_el2, x4
        adr     x4, hyp_vectors
        msr     vbar_el2, x4
        add     x3, x1, #HC_HSYS
        EL1_REGS LOAD, x3
        add     x3, x1, #HC_HOST
        LOAD    hcr_el2, mdcr_el2, x3, 112
        LOAD    elr_el2, spsr_el2, x3, 96
        isb
        ldp     x19, x20, [x3, #0]
        ldp     x21, x22, [x3, #16]
        ldp     x23, x24, [x3, #32]
        ldp     x25, x26, [x3, #48]
        ldp     x27, x28, [x3, #64]
        ldp     x29, x30, [x3, #80]
        mov     x0, xzr
        eret
        dsb     nsh
        isb
        .balign 4096
hyp_end:

        .globl  hyp_call_el1
hyp_call_el1:                           /* long hyp_call_el1(what, a, b, c): the kernel's way there */
        hvc     #0
        ret
