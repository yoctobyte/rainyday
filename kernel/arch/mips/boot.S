/*
 * Rainyday mips: the way in, as firmware on Malta and Loongson-3 enters a kernel
 * (and QEMU's -kernel with an ELF file): in CKSEG0, unmapped; a0 = the number
 * of words of the command line, a1 = 32-bit pointers to them, a2 = Malta's
 * environment or Loongson's parameters, a3 = Malta's RAM below 256 MiB. Here:
 * the CPU's registers, the vectors, the TLB's refill.
 */

#include "asm/layout.h"
#include "mips.h"

        .set    noreorder
        .set    noat

        .section .head.text, "ax"
        .globl  _start
_start:
        lui     $t0, %hi(ST_KERNEL | ST_BEV)
        addiu   $t0, $t0, %lo(ST_KERNEL | ST_BEV)
        mtc0    $t0, C0_STATUS
        ehb
        lui     $t0, %hi(__bss_start)
        daddiu  $t0, $t0, %lo(__bss_start)
        lui     $t1, %hi(_end)
        daddiu  $t1, $t1, %lo(_end)
1:      sd      $zero, 0($t0)
        daddiu  $t0, $t0, 8
        bne     $t0, $t1, 1b            /* (_end is page-aligned) */
         nop
        lui     $t0, %hi(boot_args)
        daddiu  $t0, $t0, %lo(boot_args)
        sd      $a0, 0($t0)
        sd      $a1, 8($t0)
        sd      $a2, 16($t0)
        sd      $a3, 24($t0)
        lui     $gp, %hi(cpu_entries)   /* CPU 0 */
        daddiu  $gp, $gp, %lo(cpu_entries)
        lui     $sp, %hi(boot_stack_top)
        daddiu  $sp, $sp, %lo(boot_stack_top)
        move    $fp, $zero
        jal     cpu_regs
         move   $a0, $zero
        jal     stack_canary_init
         nop
        jal     boot_tables
         nop
        move    $a0, $zero
        jal     kmain
         move   $a1, $zero
2:      wait
        b       2b
         nop

/* this CPU's TLB, vectors and way into the kernel; a0 = its number, $gp its
   struct cpu_entry. Uses t0..t2 */
        .globl  cpu_regs
cpu_regs:
        mtc0    $zero, C0_WIRED
        mtc0    $zero, C0_PAGEMASK
        dsll    $t0, $a0, 26            /* (tlb_refill finds the CPU's tables by it) */
        dmtc0   $t0, C0_CONTEXT
        lui     $t0, %hi(vectors)
        daddiu  $t0, $t0, %lo(vectors)
        mtc0    $t0, C0_EBASE           /* (written while BEV is on) */
        lui     $t0, %hi(empty_pgd)
        daddiu  $t0, $t0, %lo(empty_pgd)
        dsll    $t1, $a0, 3
        lui     $t2, %hi(pgd_current)
        daddu   $t2, $t2, $t1
        sd      $t0, %lo(pgd_current)($t2)
        lui     $t0, %hi(ST_KERNEL)
        addiu   $t0, $t0, %lo(ST_KERNEL)
        mtc0    $t0, C0_STATUS
        ehb
        mfc0    $t0, C0_CONFIG1         /* every entry a page of its own that cannot be asked for */
        srl     $t0, $t0, 25
        andi    $t0, $t0, 63
        dmtc0   $zero, C0_ENTRYLO0
        dmtc0   $zero, C0_ENTRYLO1
        lui     $t1, 0x8000
1:      sll     $t2, $t0, 13
        daddu   $t2, $t2, $t1
        dmtc0   $t2, C0_ENTRYHI
        mtc0    $t0, C0_INDEX
        ehb
        tlbwi
        bnez    $t0, 1b
         addiu  $t0, $t0, -1
        dmtc0   $zero, C0_ENTRYHI
        jr      $ra
         ehb

/* The vectors (EBase). A refill uses k0 and k1 alone, and runs too when the
   kernel touches its own mapped memory: entry.S leaves EXL before it does,
   or the refill would come as any other exception. */
        .text
        .balign 4096
vectors:
        b       tlb_refill              /* 0x000: 32-bit addressing (not used) */
         nop
        .org    vectors + 0x080
tlb_refill:                             /* 0x080 */
        dmfc0   $k0, C0_CONTEXT
        dsrl    $k0, $k0, 23            /* the CPU's number * 8 (the shift drops BadVPN2) */
        lui     $k1, %hi(pgd_current)
        daddu   $k1, $k1, $k0
        dmfc0   $k0, C0_BADVADDR
        bltz    $k0, 2f                 /* the kernel's */
         ld     $k1, %lo(pgd_current)($k1)
        dsrl32  $k0, $k0, 7             /* past the 39 bits there are tables for: no page, not a lower one's */
        bnez    $k0, 3f
         dmfc0  $k0, C0_BADVADDR
1:      dsrl    $k0, $k0, 27            /* level 1: bits 30 to 38 */
        andi    $k0, $k0, 0xFF8
        daddu   $k1, $k1, $k0
        ld      $k1, 0($k1)
        j       refill_2
         dmfc0  $k0, C0_BADVADDR
2:      lui     $k1, %hi(boot_pgd)
        daddiu  $k1, $k1, %lo(boot_pgd)
        dsll    $k0, $k0, 2             /* (0xC0..: the region's two bits; VMALLOC and IOMAP are below 2^39) */
        dsrl32  $k0, $k0, 9
        beqz    $k0, 1b
         dmfc0  $k0, C0_BADVADDR
3:      j       refill_2
         move   $k1, $zero
        .org    vectors + 0x100
        b       .                       /* 0x100: a cache failed: nothing to be trusted */
         nop
        .org    vectors + 0x180
        j       trap_entry
         nop
        .org    vectors + 0x200
        j       trap_entry
         nop
        .org    vectors + 0x400

refill_2:                               /* k1: level 1's entry, k0: the address */
        beqz    $k1, 4f
         dsrl   $k0, $k0, 18            /* level 2: bits 21 to 29 */
        andi    $k0, $k0, 0xFF8
        or      $k1, $k1, $k0
        lui     $k0, 0x9800
        dsll32  $k0, $k0, 0             /* the direct map */
        or      $k1, $k1, $k0
        ld      $k1, 0($k1)
        beqz    $k1, 4f
         andi   $k0, $k1, 4             /* E_HUGE */
        bnez    $k0, 3f
         dmfc0  $k0, C0_BADVADDR
        dsrl    $k0, $k0, 9             /* level 3: bits 13 to 20, a pair of entries */
        andi    $k0, $k0, 0xFF0
        or      $k1, $k1, $k0
        lui     $k0, 0x9800
        dsll32  $k0, $k0, 0
        or      $k1, $k1, $k0
        ld      $k0, 0($k1)
        ld      $k1, 8($k1)
        dsrl    $k0, $k0, 6
        dsrl    $k1, $k1, 6
        dmtc0   $k0, C0_ENTRYLO0
        dmtc0   $k1, C0_ENTRYLO1
        ehb
        tlbwr
        eret
3:      dsrl    $k1, $k1, 6             /* 2 MiB: two pages of 1 MiB */
        dmtc0   $k1, C0_ENTRYLO0
        ori     $k0, $zero, 0x4000      /* 1 MiB >> 6 */
        daddu   $k1, $k1, $k0
        dmtc0   $k1, C0_ENTRYLO1
        lui     $k0, PM_1M >> 16
        ori     $k0, $k0, PM_1M & 0xFFFF
        mtc0    $k0, C0_PAGEMASK
        ehb
        tlbwr
        ehb
        mtc0    $zero, C0_PAGEMASK
        ehb
        eret
4:      dmtc0   $zero, C0_ENTRYLO0      /* no table: a pair of pages that are not valid */
        dmtc0   $zero, C0_ENTRYLO1
        ehb
        tlbwr
        eret

        .section .data
        .balign 8
        .globl  kernel_delta, boot_dtb
kernel_delta:   .quad 0x200000
boot_dtb:       .quad 0

        .section .bss.pages, "aw", @nobits
        .balign 4096
        .globl  boot_pgd, empty_pgd, boot_stack, boot_stack_top, boot_args, pgd_current
boot_pgd:       .skip 4096
empty_pgd:      .skip 4096
boot_stack:     .skip 65536
boot_stack_top:
boot_args:      .skip 32
pgd_current:    .skip 16 * 8            /* each CPU's: the program's top table, in the direct map */
