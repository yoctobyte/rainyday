/*
 * Rainyday mips: the way in, as firmware enters a kernel (and QEMU's -kernel
 * with an ELF file): in KSEG0, unmapped; a0 = the number of words of the
 * command line, a1 = pointers to them, a2 = the environment, a3 = the RAM
 * below 256 MiB; or a0 = -2 and a1 = a device tree (the "UHI" way). Here:
 * the CPU's registers, the vectors, the TLB's refill.
 */

#include "asm/layout.h"
#include "mips.h"

        .set    noreorder
        .set    noat

        .section .head.text, "ax"
        .globl  _start
_start:
        lui     $t0, %hi(ST_BEV)
        mtc0    $t0, C0_STATUS
        ehb
        lui     $t0, %hi(__bss_start)
        addiu   $t0, $t0, %lo(__bss_start)
        lui     $t1, %hi(_end)
        addiu   $t1, $t1, %lo(_end)
1:      sw      $zero, 0($t0)
        addiu   $t0, $t0, 4
        bne     $t0, $t1, 1b            /* (_end is page-aligned) */
         nop
        lui     $t0, %hi(boot_args)
        addiu   $t0, $t0, %lo(boot_args)
        sw      $a0, 0($t0)
        sw      $a1, 4($t0)
        sw      $a2, 8($t0)
        sw      $a3, 12($t0)
        lui     $sp, %hi(boot_stack_top - 32)
        addiu   $sp, $sp, %lo(boot_stack_top - 32)
        move    $fp, $zero
        jal     cpu_regs
         nop
        jal     stack_canary_init
         nop
        jal     boot_firmware           /* what the loader said (setup.c) */
         nop
        move    $a0, $zero              /* (kmain(magic, 64 bits)) */
        move    $a2, $zero
        jal     kmain
         move   $a3, $zero
2:      wait
        b       2b
         nop

/* Coprocessor 0 as the kernel wants it. Uses t0..t2 */
cpu_regs:
        mtc0    $zero, C0_WIRED
        mtc0    $zero, C0_PAGEMASK
        lui     $t0, %hi(vectors)
        addiu   $t0, $t0, %lo(vectors)
        mtc0    $t0, C0_EBASE           /* (written while BEV is on) */
        lui     $t0, %hi(empty_pgd)
        addiu   $t0, $t0, %lo(empty_pgd)
        lui     $t1, %hi(pgd_current)
        sw      $t0, %lo(pgd_current)($t1)
        lui     $t0, %hi(1 << 23)       /* interrupts have a vector of their own (Cause.IV) */
        mtc0    $t0, C0_CAUSE
        lui     $t0, %hi(ST_KERNEL)
        mtc0    $t0, C0_STATUS
        ehb
        /* fall through */

/* void tlb_empty(void): every entry a page of its own that cannot be asked
   for (KSEG0's addresses), so that no two are ever alike */
        .globl  tlb_empty
tlb_empty:
        mfc0    $t0, C0_CONFIG1
        ext     $t0, $t0, 25, 6         /* the last entry's number */
        mtc0    $zero, C0_ENTRYLO0
        mtc0    $zero, C0_ENTRYLO1
        lui     $t1, 0x8000
1:      sll     $t2, $t0, 13
        addu    $t2, $t2, $t1
        mtc0    $t2, C0_ENTRYHI
        mtc0    $t0, C0_INDEX
        ehb
        tlbwi
        bnez    $t0, 1b
         addiu  $t0, $t0, -1
        mtc0    $zero, C0_ENTRYHI
        jr      $ra
         ehb

/* void tlb_drop_page(uint32_t va): its pair of pages out of the TLB */
        .globl  tlb_drop_page
tlb_drop_page:
        srl     $t0, $a0, 13
        sll     $t0, $t0, 13
        mtc0    $t0, C0_ENTRYHI
        ehb
        tlbp
        ehb
        mfc0    $t1, C0_INDEX
        bltz    $t1, 1f
         lui    $t0, 0x8000
        sll     $t2, $t1, 13
        addu    $t2, $t2, $t0
        mtc0    $t2, C0_ENTRYHI
        mtc0    $zero, C0_ENTRYLO0
        mtc0    $zero, C0_ENTRYLO1
        ehb
        tlbwi
1:      mtc0    $zero, C0_ENTRYHI
        jr      $ra
         ehb

/* The vectors (EBase). A refill uses k0 and k1 alone, and runs too when the
   kernel touches its own mapped memory: entry.S leaves EXL before it does,
   or the refill would come as any other exception. The tables are in the
   direct map: never a miss. Entries are 64 bits, their low word second. */
        .text
        .balign 4096
vectors:
        mfc0    $k0, C0_BADVADDR
        lui     $k1, %hi(boot_pgd)
        bltz    $k0, 1f                 /* the kernel's */
         addiu  $k1, $k1, %lo(boot_pgd)
        lui     $k1, %hi(pgd_current)
        lw      $k1, %lo(pgd_current)($k1)
1:      srl     $k0, $k0, 30            /* level 1: bits 30 and 31 */
        sll     $k0, $k0, 3
        addu    $k1, $k1, $k0
        lw      $k1, 4($k1)
        beqz    $k1, 4f
         mfc0   $k0, C0_BADVADDR
        srl     $k0, $k0, 18            /* level 2: bits 21 to 29 */
        andi    $k0, $k0, 0xFF8
        or      $k1, $k1, $k0
        lui     $k0, 0x8000             /* the direct map */
        or      $k1, $k1, $k0
        lw      $k1, 4($k1)
        beqz    $k1, 4f
         andi   $k0, $k1, 4             /* E_HUGE */
        bnez    $k0, 3f
         mfc0   $k0, C0_BADVADDR
        srl     $k0, $k0, 9             /* level 3: bits 13 to 20, a pair of entries */
        andi    $k0, $k0, 0xFF0
        or      $k1, $k1, $k0
        lui     $k0, 0x8000
        or      $k1, $k1, $k0
        lw      $k0, 4($k1)
        lw      $k1, 12($k1)
        rotr    $k0, $k0, 6             /* (E_NX to XI) */
        rotr    $k1, $k1, 6
        mtc0    $k0, C0_ENTRYLO0
        mtc0    $k1, C0_ENTRYLO1
        ehb
        tlbwr
        eret
3:      j       refill_huge
         rotr   $k1, $k1, 6
4:      j       trap_entry              /* no table: a fault at once. (Not an entry that says so: a 2 MiB
                                           page put here would leave that one in the TLB beside its own) */
         nop
        .org    vectors + 0x100
        b       .                       /* a cache failed: nothing to be trusted */
         nop
        .org    vectors + 0x180
        j       trap_entry
         nop
        .org    vectors + 0x200
        j       trap_entry
         nop
        .org    vectors + 0x400

refill_huge:                            /* 2 MiB: two pages of 1 MiB */
        ins     $k1, $zero, 28, 1       /* (E_HUGE) */
        mtc0    $k1, C0_ENTRYLO0
        ori     $k0, $zero, 0x4000      /* 1 MiB >> 6 */
        addu    $k1, $k1, $k0
        mtc0    $k1, C0_ENTRYLO1
        lui     $k0, PM_1M >> 16
        ori     $k0, $k0, PM_1M & 0xFFFF
        mtc0    $k0, C0_PAGEMASK
        ehb
        tlbwr
        ehb
        mtc0    $zero, C0_PAGEMASK
        ehb
        eret

        .section .data
        .balign 8
        .globl  kernel_delta
kernel_delta:   .quad 0x100000

        .section .bss.pages, "aw", @nobits
        .balign 4096
        .globl  boot_pgd, empty_pgd, boot_stack, boot_stack_top, boot_args, pgd_current
boot_pgd:       .skip 4096
empty_pgd:      .skip 4096
boot_stack:     .skip 32768
boot_stack_top:
boot_args:      .skip 16
pgd_current:    .skip 8                 /* the program's top table, in the direct map */
