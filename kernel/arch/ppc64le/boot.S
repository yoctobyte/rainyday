/*
 * Rainyday ppc64le: the way in, from Open Firmware as Linux's kernel is
 * entered: r3, r4 the initramfs and its size, r5 the firmware's client
 * interface; translation off, either byte order; and the other CPUs, started by RTAS
 * (smp.c), with r3 their index. First in the image: the loader jumps to its
 * first byte.
 */

#include "asm/layout.h"
#include "asm/trap.h"
#include "ppc64.h"

#define BE(x) ((((x) >> 24) & 0xFF) | (((x) >> 8) & 0xFF00) | (((x) << 8) & 0xFF0000) | (((x) & 0xFF) << 24))

/* From big-endian (32 or 64 bits) to little-endian, 64 bits, at the next
   instruction; uses r10, r11, LR. LITTLE_FROM_ANY may be there already: its
   first word is a trap that never happens, or else a branch over the next */
.macro  LITTLE_FROM_BIG
        .long   BE(0x7D6000A6)          /* mfmsr  r11 */
        .long   BE(0x39400001)          /* li     r10, 1 */
        .long   BE(0x794AF806)          /* sldi   r10, r10, 63 */
        .long   BE(0x614A0001)          /* ori    r10, r10, 1 (LE) */
        .long   BE(0x7D6B5378)          /* or     r11, r11, r10 */
        .long   BE(0x429F0005)          /* bcl    20, 31, .+4 */
        .long   BE(0x7D4802A6)          /* mflr   r10 */
        .long   BE(0x394A0014)          /* addi   r10, r10, 20 */
        .long   BE(0x7D5A03A6)          /* mtsrr0 r10 */
        .long   BE(0x7D7B03A6)          /* mtsrr1 r11 */
        .long   BE(0x4C000024)          /* rfid */
.endm
.macro  LITTLE_FROM_ANY
        .long   0x08000048
        b       777f
        LITTLE_FROM_BIG
777:
.endm

/* r2, r13 and SPRG0 for CPU \index; uses r9..r12. By addresses relative to here, with the direct map's bits */
.macro  CPU_REGS index
        bcl     20, 31, 1f
1:      mflr    %r12
        lis     %r10, DIRECT_MAP >> 48
        sldi    %r10, %r10, 32
        or      %r12, %r12, %r10
        addis   %r2, %r12, .TOC.-1b@ha
        addi    %r2, %r2, .TOC.-1b@l
        addis   %r13, %r2, cpu_entries@toc@ha
        addi    %r13, %r13, cpu_entries@toc@l
        sldi    %r9, \index, 7          /* (sizeof struct cpu_entry) */
        add     %r13, %r13, %r9
        mtsprg  0, %r13
        std     %r2, 8(%r13)
        std     \index, 16(%r13)
        addis   %r9, %r2, trap_entry@toc@ha
        addi    %r9, %r9, trap_entry@toc@l
        std     %r9, 24(%r13)
.endm

        .section .head.text, "ax"
        .globl _start
_start:
        LITTLE_FROM_ANY
        mr      %r29, %r3
        mr      %r30, %r4
        mr      %r31, %r5
        li      %r28, 0
        CPU_REGS %r28
        addis   %r9, %r2, __bss_start@toc@ha
        addi    %r9, %r9, __bss_start@toc@l
        addis   %r10, %r2, _end@toc@ha
        addi    %r10, %r10, _end@toc@l
        li      %r0, 0
1:      std     %r0, 0(%r9)             /* (cpu_entries is not in it: smp.c) */
        addi    %r9, %r9, 8
        cmpld   %r9, %r10
        blt     1b
        addis   %r1, %r2, boot_stack_top@toc@ha
        addi    %r1, %r1, boot_stack_top@toc@l - 64
        std     %r0, 0(%r1)
        bl      stack_canary_init
        nop
        mr      %r3, %r29
        mr      %r4, %r30
        mr      %r5, %r31
        bl      prom_init               /* the firmware's device tree, flattened; RTAS */
        nop
        bl      mmu_boot                /* the kernel's tables, told to the hypervisor */
        nop
        bl      mmu_on
        li      %r3, 0
        li      %r4, 0
        bl      kmain
        nop
2:      b       2b

/* another CPU: r3 its index */
        .globl secondary_start
        .balign 64
secondary_start:
        LITTLE_FROM_ANY
        mr      %r28, %r3
        CPU_REGS %r28
        addis   %r9, %r2, secondary_stack@toc@ha
        ld      %r1, secondary_stack@toc@l(%r9)
        addi    %r1, %r1, -64
        li      %r0, 0
        bl      mmu_on
        std     %r0, 0(%r1)             /* (a stack may be in the kernel's own maps) */
        bl      secondary_main
        nop
3:      b       3b

/* translation on; returns to the caller's address in the direct map */
mmu_on:
        mflr    %r9
        lis     %r10, DIRECT_MAP >> 48
        sldi    %r10, %r10, 32
        or      %r9, %r9, %r10
        li      %r11, 0
        mtspr   SPR_PID, %r11
        lis     %r11, AMR_BLOCKED - 0x10000
        sldi    %r11, %r11, 32
        mtspr   SPR_AMR, %r11
        lis     %r11, 0x4000            /* and none of them run */
        sldi    %r11, %r11, 32
        mtspr   SPR_IAMR, %r11
        isync
        li      %r11, 1                 /* SF */
        sldi    %r11, %r11, 63
        ori     %r11, %r11, MSR_KERNEL & 0xFFFF
        mtsrr0  %r9
        mtsrr1  %r11
        rfid

/* fw_enter(args, entry, r4): Open Firmware's client interface, or RTAS: both
   want 32 bits, big-endian, translation off, addresses below 4 GiB (a stack
   of its own here), r3 the arguments' address. Nothing but r1's low half is
   trusted to survive: what is needed after lies in fw_save, found by where
   the code is. One at a time (the big lock; at boot one CPU) */
        .text
        .globl fw_enter
fw_enter:
        mflr    %r0
        std     %r0, 16(%r1)
        mfcr    %r0
        stw     %r0, 8(%r1)
        stdu    %r1, -192(%r1)
        .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        std     %r\n, 32 + (\n - 14) * 8(%r1)
        .endr
        addis   %r9, %r2, fw_save@toc@ha
        addi    %r9, %r9, fw_save@toc@l
        std     %r1, 0(%r9)
        std     %r2, 8(%r9)
        mfmsr   %r10
        std     %r10, 16(%r9)
        mfsprg  %r10, 0
        std     %r10, 24(%r9)
        addis   %r11, %r2, fw_stack_top@toc@ha
        addi    %r11, %r11, fw_stack_top@toc@l - 128
        clrldi  %r8, %r4, 4
        mr      %r4, %r5
        clrldi  %r3, %r3, 4
        bcl     20, 31, 1f
1:      mflr    %r10
        addi    %r10, %r10, 2f - 1b
        clrldi  %r10, %r10, 4
        mtlr    %r10
        li      %r10, MSR_ME
        clrldi  %r1, %r11, 4
        mtsrr0  %r8
        mtsrr1  %r10
        rfid
2:      LITTLE_FROM_BIG
        bcl     20, 31, 3f
3:      mflr    %r10
        lis     %r11, DIRECT_MAP >> 48
        sldi    %r11, %r11, 32
        or      %r10, %r10, %r11
        addis   %r9, %r10, (fw_save - 3b)@ha
        addi    %r9, %r9, (fw_save - 3b)@l
        ld      %r1, 0(%r9)             /* (a stack may be in the kernel's own maps: not read before they are on) */
        ld      %r2, 8(%r9)
        ld      %r13, 24(%r9)
        mtsprg  0, %r13
        ld      %r11, 16(%r9)
        addi    %r10, %r10, 4f - 3b
        mtsrr0  %r10
        mtsrr1  %r11
        rfid
4:      .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld      %r\n, 32 + (\n - 14) * 8(%r1)
        .endr
        addi    %r1, %r1, 192
        ld      %r0, 16(%r1)
        mtlr    %r0
        lwz     %r0, 8(%r1)
        mtcr    %r0
        blr

        .data
        .balign 8
fw_save: .space 32

        .section .bss.pages, "aw", @nobits
        .balign 65536
        .globl boot_pgd, empty_pgd, process_table, direct_pud
boot_pgd: .space 65536                  /* the kernel's top table */
empty_pgd: .space 65536                 /* no program's */
process_table: .space 65536             /* 4096 of 16 bytes */
direct_pud: .space 4096
fw_stack: .space 16384
fw_stack_top:
boot_stack: .space 65536
        .globl boot_stack, boot_stack_top
boot_stack_top:
