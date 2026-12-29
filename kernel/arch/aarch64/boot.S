/*
 * Rainyday aarch64: the way in. The image is Linux's arm64 Image (its
 * booting.rst): a 64-byte header, loaded at a 2 MiB boundary anywhere in
 * RAM, entered with the MMU off at EL1 or EL2 and x0 = the device tree's
 * physical address. Here: down to EL1, the first page tables, the MMU on,
 * and kmain in the high half.
 *
 * The tables (4 KiB pages, 48-bit addresses):
 *   TTBR1  boot_pgd: the image at KERNEL_VMA (2 MiB blocks, 64 MiB of
 *          them), and in the direct map the GiBs that hold the image and
 *          the device tree (vm.c adds the rest of RAM once it has read it)
 *   TTBR0  idmap: the GiB the image runs in, for the moment the MMU comes on
 */

#include "asm/layout.h"

#define BLOCK_NORMAL    0x701           /* valid block, AF, inner shareable, attribute 0 (write-back) */
#define UXN             (1 << 54)
#define PXN             (1 << 53)
#define TABLE           3

/* MAIR: 0 normal write-back, 1 device nGnRE, 2 normal non-cacheable (vm.c) */
#define MAIR_VALUE      0x4404FF

/* T0SZ = T1SZ = 16 (48 bits); walks write-back, inner shareable; TG0 4K, TG1 4K */
#define TCR_VALUE       (16 | 1 << 8 | 1 << 10 | 3 << 12 | 16 << 16 | 1 << 24 | 1 << 26 | 3 << 28 | 2 << 30)

/* the RES1 bits of ARMv8.0; M, C, I, SA, SA0; for programs: DC ZVA, CTR_EL0,
   cache maintenance by address, WFI and WFE not trapped */
#define SCTLR_MMU_OFF   0x30D00800
#define SCTLR_MMU_ON    (SCTLR_MMU_OFF | 1 | 1 << 2 | 1 << 3 | 1 << 4 | 1 << 12 | 1 << 14 | 1 << 15 | 1 << 16 | 1 << 18 | 1 << 26)

        .section .head.text, "ax"
        .globl _start
_start:
        add     x13, x18, #0x16         /* code0: nothing done, but its bytes begin "MZ": a PE program for UEFI */
        b       start                   /* code1 */
        .quad   0                       /* text_offset */
        .quad   _image_size             /* with the bss (the linker script) */
        .quad   0xA                     /* little-endian, 4 KiB pages, anywhere in RAM */
        .quad   0, 0, 0
        .ascii  "ARM\x64"
        .long   pe - _start

        /* the PE32+ headers (UEFI 2.10, 2.1.1; the PE format's own names), the
           file's offsets the same as memory's; efi_entry: arch/common/efi_stub.c */
        .balign 8
pe:     .ascii  "PE\0\0"
        .short  0xAA64, 2               /* Machine: ARM64; sections */
        .long   0, 0, 0
        .short  sections - optional
        .short  0x206                   /* an executable, without line numbers and debug data */
optional:
        .short  0x20B                   /* PE32+ */
        .byte   2, 0
        .long   _pe_text_size, _pe_data_size, 0
        .long   _pe_entry
        .long   0x1000                  /* BaseOfCode */
        .quad   0                       /* ImageBase */
        .long   0x1000, 0x1000          /* SectionAlignment, FileAlignment */
        .short  0, 0
        .short  3, 0                    /* the image's version: 3 on, loaders offer the initramfs by LoadFile2 */
        .short  0, 0
        .long   0
        .long   _image_size, 0x1000     /* SizeOfImage, SizeOfHeaders */
        .long   0
        .short  10, 0x100               /* an EFI application; NX_COMPAT */
        .quad   0, 0, 0, 0              /* stack and heap */
        .long   0, 6
        .quad   0, 0, 0, 0, 0, 0        /* the directories: none */
sections:
        .ascii  ".text\0\0\0"
        .long   _pe_text_size, 0x1000, _pe_text_size, 0x1000, 0, 0
        .short  0, 0
        .long   0x60000020              /* code, executed and read */
        .ascii  ".data\0\0\0"
        .long   _pe_data_all, _pe_data, _pe_data_size, _pe_data, 0, 0
        .short  0, 0
        .long   0xC0000040              /* read and written */
        .balign 4096

/* efi_enter(kernel, tree, bytes): UEFI has let go; the kernel copied to x0
   in memory proper (the MMU is off when it starts), and this code too */
        .globl  efi_enter
efi_enter:
        msr     daifset, #15
        mov     x19, x0
        mov     x20, x1
        add     x1, x0, x2
        bl      clean
        adrp    x0, _start
        add     x1, x0, #0x4000
        bl      clean
        ic      iallu
        dsb     sy
        isb
        mov     x3, #(1 | 1 << 2 | 1 << 12)     /* M, C, I */
        mrs     x1, currentel
        cmp     x1, #(2 << 2)
        b.eq    1f
        mrs     x2, sctlr_el1
        bic     x2, x2, x3
        msr     sctlr_el1, x2
        b       2f
1:      mrs     x2, sctlr_el2
        bic     x2, x2, x3
        msr     sctlr_el2, x2
2:      isb
        ic      iallu
        dsb     sy
        isb
        mov     x0, x20
        mov     x1, xzr
        mov     x2, xzr
        mov     x3, xzr
        br      x19

/* [x0, x1) written back from the data cache. Uses x2, x3 */
clean:
        mrs     x2, ctr_el0
        ubfx    x2, x2, #16, #4
        mov     x3, #4
        lsl     x2, x3, x2
1:      dc      cvac, x0
        add     x0, x0, x2
        cmp     x0, x1
        b.lo    1b
        dsb     sy
        ret

start:
        msr     daifset, #15
        mov     x21, x0                 /* the device tree */
        mrs     x22, currentel
        bl      to_el1

        /* the bss zeroed, with the MMU (so the data cache) off: any stale
           lines over it dropped first, and again after, so that none
           hides what is written here */
        adrp    x0, __bss_start
        adrp    x1, _end
        bl      invalidate
        adrp    x0, __bss_start
        adrp    x1, _end
1:      stp     xzr, xzr, [x0], #16
        cmp     x0, x1
        b.lo    1b

        adrp    x20, _start             /* where the image is */

        /* the image: level 0 slot 511, level 1 slot 510, 32 blocks */
        adrp    x0, boot_pgd
        adrp    x1, image_pud
        orr     x2, x1, #TABLE
        str     x2, [x0, #511 * 8]
        adrp    x3, image_pmd
        orr     x2, x3, #TABLE
        str     x2, [x1, #510 * 8]
        ldr     x4, =(BLOCK_NORMAL | UXN)
        orr     x2, x20, x4
        mov     x5, #32
2:      str     x2, [x3], #8
        add     x2, x2, #0x200000
        subs    x5, x5, #1
        b.ne    2b

        /* the direct map: slot 256; the GiBs of the image and of the tree */
        adrp    x1, direct_pud
        orr     x2, x1, #TABLE
        str     x2, [x0, #256 * 8]
        ldr     x4, =(BLOCK_NORMAL | UXN | PXN)
        mov     x2, x20
        bl      map_gib
        adrp    x2, _end
        bl      map_gib
        mov     x2, x21
        bl      map_gib
        add     x2, x21, #0x200000      /* (a tree is at most 2 MiB) */
        bl      map_gib

        /* the identity map: the GiB this runs in */
        adrp    x1, idmap_pgd
        adrp    x3, idmap_pud
        orr     x2, x3, #TABLE
        ubfx    x5, x20, #39, #9
        str     x2, [x1, x5, lsl #3]
        ubfx    x5, x20, #30, #9
        and     x2, x20, #~0x3FFFFFFF
        ldr     x4, =(BLOCK_NORMAL | UXN)
        orr     x2, x2, x4
        str     x2, [x3, x5, lsl #3]

        adrp    x0, __bss_start
        adrp    x1, _end
        bl      invalidate

        bl      mmu_on                  /* (back in the high half) */

        ldr     x0, =kernel_delta
        str     x20, [x0]
        ldr     x0, =boot_dtb
        str     x21, [x0]
        ubfx    x22, x22, #2, #2
        cmp     x22, #2
        cset    w1, eq
        ldr     x0, =boot_el2
        str     w1, [x0]
        msr     tpidr_el1, xzr          /* CPU 0 */
        ldr     x0, =boot_stack_top
        mov     sp, x0
        mov     x29, xzr
        mov     x30, xzr
        bl      stack_canary_init
        mov     x0, x21
        mov     x1, xzr
        bl      kmain
3:      wfi
        b       3b

/* the GiB of physical address x2 into the direct map (x1 its table, x4 the
   attributes); past 512 GiB: left out. Uses x5, x6 */
map_gib:
        lsr     x5, x2, #30
        cmp     x5, #512
        b.hs    1f
        lsl     x6, x5, #30
        orr     x6, x6, x4
        str     x6, [x1, x5, lsl #3]
1:      ret

/* [x0, x1) out of the data cache, to the point of coherency, not written
   back. Uses x2, x3 */
invalidate:
        mrs     x2, ctr_el0
        ubfx    x2, x2, #16, #4
        mov     x3, #4
        lsl     x2, x3, x2              /* the smallest line, bytes */
1:      dc      ivac, x0
        add     x0, x0, x2
        cmp     x0, x1
        b.lo    1b
        dsb     sy
        ret

/* at EL2: EL1 set up and entered; at EL1: nothing. Returns to its caller at
   EL1. Uses x0, x1 */
to_el1:
        ldr     x0, =SCTLR_MMU_OFF
        mrs     x1, currentel
        cmp     x1, #(2 << 2)
        b.eq    1f
        msr     sctlr_el1, x0
        isb
        ret
1:      msr     sctlr_el1, x0
        ldr     x0, =0x30C50830         /* EL2's MMU off, little-endian: its RES1 bits */
        msr     sctlr_el2, x0
        adrp    x0, hyp_vectors         /* what stays there: hyp.S */
        add     x0, x0, #:lo12:hyp_vectors
        msr     vbar_el2, x0
        isb
        mov     x0, #(1 << 31)          /* HCR_EL2.RW: EL1 is AArch64 */
        msr     hcr_el2, x0
        mrs     x0, cnthctl_el2
        orr     x0, x0, #3              /* the counter and timer: EL1's */
        msr     cnthctl_el2, x0
        msr     cntvoff_el2, xzr
        mov     x0, #0x33FF             /* no FP or SIMD trap */
        msr     cptr_el2, x0
        msr     hstr_el2, xzr
        msr     vttbr_el2, xzr
        mrs     x0, midr_el1
        msr     vpidr_el2, x0
        mrs     x0, mpidr_el1
        msr     vmpidr_el2, x0
        mrs     x0, id_aa64dfr0_el1     /* the PMU's counters: all EL1's; no debug traps */
        ubfx    x0, x0, #8, #4
        cbz     x0, 2f
        cmp     x0, #15
        b.eq    2f
        mrs     x0, pmcr_el0
        ubfx    x0, x0, #11, #5
        b       3f
2:      mov     x0, xzr
3:      msr     mdcr_el2, x0
        mrs     x0, id_aa64pfr0_el1     /* a GICv3's system registers: EL1 may use them */
        ubfx    x0, x0, #24, #4
        cbz     x0, 4f
        mrs     x0, s3_4_c12_c9_5       /* ICC_SRE_EL2: SRE, Enable */
        mov     x1, #9
        orr     x0, x0, x1
        msr     s3_4_c12_c9_5, x0
        isb
        msr     s3_4_c12_c11_0, xzr     /* ICH_HCR_EL2 */
4:      mov     x0, #0x3C5              /* EL1h, everything masked */
        msr     spsr_el2, x0
        msr     elr_el2, x30
        eret

/* the MMU on with the boot tables; returns to the caller's high address.
   Uses x0-x2 */
mmu_on:
        ldr     x0, =MAIR_VALUE
        msr     mair_el1, x0
        ldr     x0, =TCR_VALUE
        mrs     x1, id_aa64mmfr0_el1    /* the physical address size (at most 48 bits) */
        and     x1, x1, #0xF
        mov     x2, #5
        cmp     x1, x2
        csel    x1, x1, x2, lo
        orr     x0, x0, x1, lsl #32
        msr     tcr_el1, x0
        adrp    x0, idmap_pgd
        msr     ttbr0_el1, x0
        adrp    x0, boot_pgd
        msr     ttbr1_el1, x0
        isb
        tlbi    vmalle1
        ic      iallu
        dsb     nsh
        isb
        mov     x0, #(3 << 20)          /* CPACR: FP and SIMD on */
        msr     cpacr_el1, x0
        mov     x0, #2                  /* CNTKCTL: programs read the virtual counter */
        msr     cntkctl_el1, x0
        ldr     x0, =vectors
        msr     vbar_el1, x0
        ldr     x0, =SCTLR_MMU_ON
        msr     sctlr_el1, x0
        isb
        adrp    x0, _start              /* the return address: from where it runs to where it is linked */
        sub     x30, x30, x0
        ldr     x0, =_start
        add     x30, x30, x0
        ret

/* another CPU (PSCI CPU_ON; smp.c): MMU off, x0 = its index */
        .globl secondary_start
secondary_start:
        msr     daifset, #15
        mov     x19, x0
        bl      to_el1
        bl      mmu_on
        msr     tpidr_el1, x19
        ldr     x0, =secondary_stack
        ldr     x0, [x0]
        mov     sp, x0
        mov     x29, xzr
        mov     x30, xzr
        bl      secondary_main
1:      wfi
        b       1b

/* ttbr1_load(pa): the kernel's tables are those at pa from here on. Called at
   its physical address, while TTBR0 still has the identity map: between the
   old tables and the new ones there are none, so no TLB ever has both. */
        .globl ttbr1_load
ttbr1_load:
        adrp    x1, empty_pgd
        msr     ttbr1_el1, x1
        isb
        tlbi    vmalle1
        dsb     nsh
        isb
        msr     ttbr1_el1, x0
        isb
        ret

        .ltorg

        .section .data
        .balign 8
        .globl kernel_delta, boot_dtb, boot_el2
kernel_delta:   .quad 0
boot_dtb:       .quad 0
boot_el2:       .long 0, 0              /* entered at EL2: hyp.S is there, the kernel's timer is the physical one */

        .section .bss.pages, "aw", %nobits
        .balign 8192
        .globl kpti_pgd, boot_pgd, direct_pud, empty_pgd, boot_stack, boot_stack_top
boot_pgd:       .skip 4096
kpti_pgd:       .skip 4096              /* (right after it: entry.S) what a program runs on with KPTI */
direct_pud:     .skip 4096
image_pud:      .skip 4096
image_pmd:      .skip 4096
idmap_pgd:      .skip 4096
idmap_pud:      .skip 4096
empty_pgd:      .skip 4096              /* TTBR0 while no process's space is loaded */
boot_stack:     .skip 65536
boot_stack_top:
