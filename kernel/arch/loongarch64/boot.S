/*
 * Rainyday loongarch64: the way in, as Linux's kernel is entered (QEMU's
 * -kernel with an ELF file): direct addressing (no translation), a0 = 1, a1 =
 * the command line, a2 = the EFI system table, all physical; the other cores
 * wait in the firmware for a mailbox message (smp.c). Here: the CPU's
 * windows (the direct map), the page tables' registers, the TLB's refill.
 */

#include "asm/layout.h"
#include "loongarch.h"

        .section .head.text, "ax"
        .globl _start
_start:
        move    $s0, $a1
        move    $s1, $a2
        bl      windows
        la.pcrel $t0, __bss_start
        la.pcrel $t1, _end
1:      st.d    $zero, $t0, 0
        addi.d  $t0, $t0, 8
        bltu    $t0, $t1, 1b
        la.pcrel $t0, boot_args
        st.d    $s0, $t0, 0
        st.d    $s1, $t0, 8
        la.pcrel $r21, cpu_entries      /* CPU 0 */
        la.pcrel $sp, boot_stack_top
        move    $fp, $zero
        bl      cpu_regs
        bl      stack_canary_init
        bl      boot_tables
        move    $a0, $zero
        move    $a1, $zero
        bl      kmain
2:      idle    0
        b       2b

/* another core (smp.c): direct addressing */
        .globl secondary_start
secondary_start:
        bl      windows
        la.pcrel $t0, secondary_index
        ld.d    $s0, $t0, 0
        la.pcrel $r21, cpu_entries
        slli.d  $t0, $s0, 6             /* (sizeof struct cpu_entry) */
        add.d   $r21, $r21, $t0
        st.d    $s0, $r21, 16
        la.pcrel $t0, secondary_stack
        ld.d    $sp, $t0, 0
        move    $fp, $zero
        bl      cpu_regs
        bl      secondary_main
1:      idle    0
        b       1b

/* the direct map's window, and translation on; returns to the caller's
   address in the window. Uses t0, t1 */
windows:
        li.d    $t0, 0x8000000000000001 /* uncached, the kernel's alone */
        csrwr   $t0, CSR_DMW0
        li.d    $t0, 0x9000000000000011 /* cached */
        csrwr   $t0, CSR_DMW0 + 1
        csrwr   $zero, CSR_DMW0 + 2
        csrwr   $zero, CSR_DMW0 + 3
        li.d    $t1, DIRECT_MAP
        or      $ra, $ra, $t1
        la.pcrel $t0, 1f
        or      $t0, $t0, $t1
        jr      $t0                     /* (direct addressing looks at the low bits only) */
1:      li.w    $t0, 0xb0               /* PLV 0, no interrupts, translation; direct accesses cached */
        csrwr   $t0, CSR_CRMD
        ret

/* this CPU's page table walk, its ways into the kernel */
cpu_regs:
        st.d    $zero, $r21, 0
        move    $t0, $r21
        csrwr   $t0, CSR_KS3
        csrwr   $zero, CSR_ECFG
        csrwr   $zero, CSR_TCFG
        li.w    $t0, 1
        csrwr   $t0, CSR_EUEN
        /* 512 entries of 8 bytes a level: at 12, 21, 30, 39 */
        li.w    $t0, 12 | 9 << 5 | 21 << 10 | 9 << 15 | 30 << 20 | 9 << 25
        csrwr   $t0, CSR_PWCL
        li.w    $t0, 39 | 9 << 6
        csrwr   $t0, CSR_PWCH
        li.w    $t0, 12
        csrwr   $t0, CSR_STLBPS
        li.w    $t0, 12
        csrwr   $t0, CSR_TLBREHI
        csrwr   $zero, CSR_ASID
        li.d    $t1, 0x0000FFFFFFFFFFFF
        la.pcrel $t0, empty_pgd
        and     $t0, $t0, $t1
        csrwr   $t0, CSR_PGDL
        la.pcrel $t0, boot_pgd
        and     $t0, $t0, $t1
        csrwr   $t0, CSR_PGDH
        la.pcrel $t0, tlb_refill
        and     $t0, $t0, $t1
        csrwr   $t0, CSR_TLBRENTRY
        la.pcrel $t0, machine_error
        and     $t0, $t0, $t1
        csrwr   $t0, CSR_MERRENTRY
        la.pcrel $t0, trap_entry
        csrwr   $t0, CSR_EENTRY
        invtlb  0, $zero, $zero
        ret

/* No translation in the TLB: walked here, in direct addressing with t0 alone.
   (QEMU 10.2.1's LDPTE loses the bits above the address, so E_NX has no effect
   there; entries loaded by hand keep it, but its CPU then hangs at the first
   such fault, in the exception's entry: ticket 0177.) */
        .text
        .balign 4096
tlb_refill:
        csrwr   $t0, CSR_TLBRSAVE
        csrrd   $t0, CSR_PGD
        lddir   $t0, $t0, 3
        beqz    $t0, 1f
        lddir   $t0, $t0, 2
        beqz    $t0, 1f
        lddir   $t0, $t0, 1
        beqz    $t0, 1f
        ldpte   $t0, 0
        ldpte   $t0, 1
        tlbfill
        csrrd   $t0, CSR_TLBRSAVE
        ertn
1:      csrwr   $zero, CSR_TLBRELO0     /* no table: a pair of pages that are not valid */
        csrwr   $zero, CSR_TLBRELO1
        csrrd   $t0, CSR_TLBREHI
        bstrins.d $t0, $zero, 5, 0
        ori     $t0, $t0, 12
        csrwr   $t0, CSR_TLBREHI
        tlbfill
        csrrd   $t0, CSR_TLBRSAVE
        ertn
        .balign 4096
machine_error:                          /* (memory or a cache failed: nothing to be trusted) */
        b       machine_error

        .section .data
        .balign 8
        .globl kernel_delta, boot_dtb, boot_args
kernel_delta:   .quad 0x200000
boot_dtb:       .quad 0

        .section .bss.pages, "aw", %nobits
        .balign 4096
        .globl boot_pgd, empty_pgd, boot_stack, boot_stack_top
boot_pgd:       .skip 4096
empty_pgd:      .skip 4096
boot_stack:     .skip 65536
boot_stack_top:
boot_args:      .skip 16
