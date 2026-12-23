/*
 * Rainyday arm: the way in, for ARMv7 with LPAE. The image has the header of
 * a zImage (its magic number at 0x24), so U-Boot's bootz and a Raspberry
 * Pi's firmware take it as well as QEMU's -kernel: entered with the MMU and
 * the data cache off, r2 = the device tree's physical address, at any 4 KiB
 * boundary within the first 128 MiB of RAM. Here: out of hypervisor mode if
 * it is that, the first page tables, the MMU on, and kmain in the high half.
 *
 * The tables (LPAE: 64-bit entries, 4 KiB pages):
 *   TTBR1  entries 2 and 3 of boot_pgd -> boot_pmds (2 MiB each):
 *          the image at KERNEL_VMA, in pages (image_ptes): its text read-only,
 *          the rest not executable; in the direct map the 2 MiB pieces with the
 *          device tree and the image (vm.c adds the rest of RAM)
 *   TTBR0  idmap: the GiB the image runs in, and the image at KERNEL_VMA, for
 *          the moment the MMU comes on: TTBCR gives it all addresses then
 *          (RAM may be in the upper half), and its lower half after. (RAM
 *          from 0xC0000000: not handled, that GiB is the image's.)
 * The other CPUs come in at secondary_start, by PSCI (arch/common/smp_psci.c).
 */

#include "asm/layout.h"

#define PAGE_TEXT       0x783           /* page, AF, inner shareable, read-only, attribute 0 (write-back) */
#define PAGE_DATA       0x703
#define BLOCK_NORMAL    0x701
#define XN_HI           0x00600000      /* XN, PXN, in the upper word */
#define TABLE           3

/* MAIR0: 0 normal write-back, 1 device, 2 normal non-cacheable (vm.c) */
#define MAIR_VALUE      0x004404FF

/* EAE; T0SZ = 0; T1SZ = 1: TTBR1 the upper 2 GiB; walks write-back, inner shareable */
#define TTBCR_VALUE     (1 << 31 | 1 << 8 | 1 << 10 | 3 << 12 | 1 << 16 | 1 << 24 | 1 << 26 | 3 << 28)
#define TTBCR_IDMAP     (TTBCR_VALUE & ~(1 << 16))      /* T1SZ = 0: TTBR0 for everything */

        .syntax unified
        .arch   armv7-a
        .arch_extension virt
        .fpu    neon
        .arm

        /* rd = the physical address of sym (r7: physical less linked) */
        .macro PA rd, sym
        ldr     \rd, =\sym
        add     \rd, \rd, r7
        .endm

        .section .head.text, "ax"
        .globl _start
_start:
        .rept 8
        mov     r0, r0
        .endr
        b       start
        .word   0x016F2818              /* zImage */
        .word   0                       /* it starts wherever it is */
        .word   _image_file             /* and is this long */
        .word   0x04030201              /* little-endian */

start:
        cpsid   aif
        mov     r10, r2                 /* the device tree */
        bl      to_svc
        adr     r8, _start              /* where the image is */
        ldr     r7, =_start
        sub     r7, r8, r7

        /* the bss zeroed, with the MMU (so the data cache) off: any stale
           lines over it dropped first, and again after */
        PA      r0, __bss_start
        PA      r1, _end
        bl      invalidate
        PA      r0, __bss_start
        PA      r1, _end
        mov     r2, #0
        mov     r3, #0
1:      strd    r2, r3, [r0], #8
        cmp     r0, r1
        blo     1b

        /* boot_pgd: entries 2 and 3 */
        PA      r0, boot_pgd
        PA      r1, boot_pmds
        orr     r2, r1, #TABLE
        str     r2, [r0, #2 * 8]
        add     r2, r2, #4096
        str     r2, [r0, #3 * 8]

        /* the image: its level-3 tables, then its pages */
        ldr     r2, =((KERNEL_VMA - KERNEL_LOW) >> 21) * 8
        add     r2, r1, r2
        PA      r3, image_ptes
        orr     r4, r3, #TABLE
        mov     r5, #(IMAGE_MAX >> 21)
2:      str     r4, [r2], #8
        add     r4, r4, #4096
        subs    r5, r5, #1
        bne     2b
        mov     r4, r8
        PA      r5, __data_start
        PA      r6, _end
3:      cmp     r4, r5
        ldrlo   r2, =PAGE_TEXT
        ldrhs   r2, =PAGE_DATA
        orr     r2, r2, r4
        movlo   r12, #0
        movhs   r12, #XN_HI
        str     r2, [r3], #4
        str     r12, [r3], #4
        add     r4, r4, #4096
        cmp     r4, r6
        blo     3b

        /* the direct map: the tree's pieces (at most 2 MiB long), the
           image's; RAM begins at a multiple of 128 MiB */
        and     r9, r8, #0xF8000000
        mov     r4, r10
        bl      map_piece
        add     r4, r10, #0x200000
        bl      map_piece
        lsr     r4, r8, #21             /* the image: from its first 2 MiB to its last */
        lsl     r4, r4, #21
4:      bl      map_piece
        add     r4, r4, #0x200000
        cmp     r4, r6
        blo     4b

        /* the identity map: the GiB this runs in; and the image */
        PA      r0, idmap_pgd
        lsr     r2, r8, #30
        lsl     r3, r2, #30
        ldr     r4, =BLOCK_NORMAL
        orr     r3, r3, r4
        str     r3, [r0, r2, lsl #3]
        PA      r1, boot_pgd
        ldr     r3, [r1, #3 * 8]
        str     r3, [r0, #3 * 8]

        PA      r0, __bss_start
        PA      r1, _end
        bl      invalidate
        ldr     lr, =high

/* the MMU on, with boot.S's tables, and what else each CPU has of its own;
   then to lr, an address in the image. Uses r0, r1 */
mmu_on:
        mrc     p15, 0, r0, c0, c0, 0   /* Cortex-A7, A12, A15, A17: ACTLR.SMP, or their caches stay off or alone */
        ldr     r1, =0xFF00FFF0
        and     r0, r0, r1
        ldr     r1, =0x4100C070
        cmp     r0, r1
        ldrne   r1, =0x4100C0D0
        cmpne   r0, r1
        ldrne   r1, =0x4100C0E0
        cmpne   r0, r1
        ldrne   r1, =0x4100C0F0
        cmpne   r0, r1
        bne     5f
        mrc     p15, 0, r0, c1, c0, 1
        tst     r0, #0x40
        orreq   r0, r0, #0x40
        mcreq   p15, 0, r0, c1, c0, 1
5:      ldr     r0, =MAIR_VALUE
        mcr     p15, 0, r0, c10, c2, 0
        mov     r0, #0
        mcr     p15, 0, r0, c10, c2, 1
        ldr     r0, =TTBCR_IDMAP
        mcr     p15, 0, r0, c2, c0, 2
        mov     r1, #0
        PA      r0, idmap_pgd
        mcrr    p15, 0, r0, r1, c2      /* TTBR0 */
        PA      r0, boot_pgd
        add     r0, r0, #2 * 8
        mcrr    p15, 1, r0, r1, c2      /* TTBR1 */
        isb
        mcr     p15, 0, r1, c8, c7, 0   /* TLBIALL */
        mcr     p15, 0, r1, c7, c5, 0   /* ICIALLU */
        mcr     p15, 0, r1, c7, c5, 6   /* BPIALL */
        dsb     nsh
        isb
        mrc     p15, 0, r0, c1, c0, 2   /* CPACR: VFP and NEON on, all registers */
        orr     r0, r0, #0xF << 20
        bic     r0, r0, #3 << 30
        mcr     p15, 0, r0, c1, c0, 2
        isb
        mov     r0, #1 << 30
        vmsr    fpexc, r0
        mov     r0, #2                  /* CNTKCTL: programs read the virtual counter */
        mcr     p15, 0, r0, c14, c1, 0
        ldr     r0, =vectors
        mcr     p15, 0, r0, c12, c0, 0  /* VBAR */
        mrc     p15, 0, r0, c1, c0, 0   /* SCTLR: M, C, branch prediction, I; not A, V, EE, TE, WXN, UWXN */
        ldr     r1, =(1 | 1 << 2 | 1 << 5 | 1 << 11 | 1 << 12 | 1 << 16 | 1 << 18)
        orr     r0, r0, r1
        ldr     r1, =(1 << 1 | 1 << 13 | 1 << 19 | 1 << 20 | 1 << 25 | 1 << 30)
        bic     r0, r0, r1
        dsb     sy
        mcr     p15, 0, r0, c1, c0, 0
        isb
        ldr     pc, =1f
        .ltorg

        .text
1:      ldr     r0, =TTBCR_VALUE        /* TTBR1 from here on (this runs at the same place by both) */
        mcr     p15, 0, r0, c2, c0, 2
        isb
        mov     r0, #0
        mcr     p15, 0, r0, c8, c7, 0
        dsb     nsh
        isb
        bx      lr

secondary_high:
        mcr     p15, 0, r10, c13, c0, 4 /* TPIDRPRW: its number */
        ldr     r0, =secondary_stack
        ldr     sp, [r0]
        mov     r11, #0
        mov     lr, #0
        bl      secondary_main
1:      wfi
        b       1b
        .ltorg

high:
        ldr     r0, =kernel_delta
        str     r8, [r0]
        ldr     r0, =boot_dtb
        str     r10, [r0]
        ldr     r0, =ram_base
        str     r9, [r0]
        mov     r0, #0
        mcr     p15, 0, r0, c13, c0, 4  /* TPIDRPRW: CPU 0 */
        ldr     sp, =boot_stack_top
        mov     r11, #0
        mov     lr, #0
        bl      stack_canary_init
        mov     r0, #0
        mov     r2, #0
        mov     r3, #0
        bl      kmain
1:      wfi
        b       1b
        .ltorg

        .section .head.text, "ax"
/* another CPU, started by PSCI: the MMU off, r0 its number */
        .globl  secondary_start
secondary_start:
        cpsid   aif
        mov     r10, r0
        bl      to_svc
        adr     r8, secondary_start
        ldr     r7, =secondary_start
        sub     r7, r8, r7
        ldr     lr, =secondary_high
        b       mmu_on
        .ltorg

/* the 2 MiB with physical address r4 into the direct map (r1 boot_pmds, r9
   where RAM begins), outside its reach: left out. Uses r2, r3, r12 */
map_piece:
        mov     r12, #XN_HI
        subs    r2, r4, r9
        bxlo    lr
        cmp     r2, #DIRECT_MAP_SIZE
        bxhs    lr
        lsr     r2, r2, #21
        lsr     r3, r4, #21
        lsl     r3, r3, #21
        orr     r3, r3, #(BLOCK_NORMAL & 0xFF)
        orr     r3, r3, #(BLOCK_NORMAL & 0xFF00)
        add     r2, r1, r2, lsl #3
        stm     r2, {r3, r12}
        bx      lr

/* [r0, r1) out of the data cache, to the point of coherency, not written
   back. Uses r2, r3 */
invalidate:
        mrc     p15, 0, r2, c0, c0, 1   /* CTR */
        ubfx    r2, r2, #16, #4
        mov     r3, #4
        lsl     r2, r3, r2              /* the smallest line, bytes */
1:      mcr     p15, 0, r0, c7, c6, 1   /* DCIMVAC */
        add     r0, r0, r2
        cmp     r0, r1
        blo     1b
        dsb     sy
        bx      lr

/* in hypervisor mode: supervisor mode set up and entered; else: that mode.
   Uses r0, r1 */
to_svc:
        mrs     r0, cpsr
        and     r0, r0, #0x1F
        cmp     r0, #0x1A
        beq     1f
        mov     r0, lr                  /* (each mode has an LR of its own) */
        msr     cpsr_c, #0xD3
        bx      r0
1:      mov     r1, #0
        mcr     p15, 4, r1, c1, c1, 0   /* HCR: nothing trapped */
        mcr     p15, 4, r1, c1, c1, 3   /* HSTR */
        ldr     r0, =0x33FF
        mcr     p15, 4, r0, c1, c1, 2   /* HCPTR: no VFP or NEON trap */
        mrc     p15, 0, r0, c9, c12, 0  /* PMCR.N: the performance counters, all of them ours */
        ubfx    r0, r0, #11, #5
        mcr     p15, 4, r0, c1, c1, 1   /* HDCR */
        mrc     p15, 4, r0, c14, c1, 0
        orr     r0, r0, #3              /* CNTHCTL: the counter and timer too */
        mcr     p15, 4, r0, c14, c1, 0
        mcrr    p15, 4, r1, r1, c14     /* CNTVOFF */
        mcrr    p15, 6, r1, r1, c2      /* VTTBR */
        mrc     p15, 0, r0, c0, c0, 0
        mcr     p15, 4, r0, c0, c0, 0   /* VPIDR */
        mrc     p15, 0, r0, c0, c0, 5
        mcr     p15, 4, r0, c0, c0, 5   /* VMPIDR */
        mrc     p15, 0, r0, c0, c1, 1   /* ID_PFR1: a GICv3's system registers: ours to use */
        lsrs    r0, r0, #28
        beq     2f
        mrc     p15, 4, r0, c12, c9, 5  /* ICC_HSRE: SRE, Enable */
        orr     r0, r0, #9
        mcr     p15, 4, r0, c12, c9, 5
        isb
        mcr     p15, 4, r1, c12, c11, 0 /* ICH_HCR */
2:      mov     r0, #0xD3               /* supervisor mode, everything masked */
        msr     spsr_hyp, r0
        msr     elr_hyp, lr
        eret
        .ltorg

        .section .data
        .balign 8
        .globl  kernel_delta, boot_dtb, ram_base
kernel_delta:   .quad 0
boot_dtb:       .quad 0
ram_base:       .quad 0

        .section .bss.pages, "aw", %nobits
        .balign 4096
        .globl  boot_pgd, boot_pmds, empty_pgd, boot_stack, boot_stack_top
boot_pgd:       .skip 4096
boot_pmds:      .skip 8192
image_ptes:     .skip (IMAGE_MAX >> 21) * 4096
idmap_pgd:      .skip 4096
empty_pgd:      .skip 4096              /* TTBR0 while no process's space is loaded */
boot_stack:     .skip 65536
boot_stack_top:
