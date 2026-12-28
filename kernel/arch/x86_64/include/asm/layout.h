/* Rainyday x86-64 address-space layout and segment selectors. Included by both
   C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KIMAGE_PTS      32                  /* the kernel window (boot.S): 32 x 2 MiB = 64 MiB of image, 4 KiB pages */
#define KERNEL_VMA      0xFFFFFFFF80000000  /* the kernel image: phys kernel_delta maps here */
#define ARCH_IMAGE_OFFSET 0x100000          /* the image starts this far past it (linked for 1 MiB) */
#define ARCH_KERNEL_DELTA                   /* (a loader may put the image elsewhere: boot.S's kernel_delta) */
#define DIRECT_MAP      0xFFFF800000000000  /* all physical memory maps here */
#define DIRECT_MAP_SIZE 0x100000000         /* 4 GiB, set up by boot.S (devices too) */
#define RAM_BASE        0x0                 /* the RAM the page allocator manages: */
#define RAM_SIZE        0x0000400000000000  /* at most 64 TiB, PML4 slots 256..383 */
#define ARCH_DIRECT_MAP_GROWS               /* RAM past 4 GiB: vm.c arch_direct_map */
#define VMALLOC_BASE    0xFFFFC00000000000  /* kmalloc's large blocks: PML4 slot 384 */
#define VMALLOC_SIZE    0x0000008000000000  /* one PML4 slot, 512 GiB */
#define IOMAP_BASE      0xFFFFC08000000000  /* device memory past the direct map: PML4 slot 385 */
#define IOMAP_SIZE      0x0000008000000000

/* Linux's GDT layout, since user mode sees the selectors (in its signal
   frames, in ptrace's registers; a debugger tells 64-bit code from 32-bit
   by CS 0x33 against 0x23). SYSCALL/SYSRET fix the order: STAR[47:32] =
   KERNEL_CS (SS = +8), STAR[63:48] = USER32_CS, so SYSRET loads SS = +8,
   CS = +16 (64-bit). */
#define KERNEL_CS       0x10
#define KERNEL_DS       0x18
#define USER32_CS       0x23                /* 0x20 | RPL 3: 32-bit code */
#define USER_DS         0x2B                /* 0x28 | RPL 3 */
#define USER_CS         0x33                /* 0x30 | RPL 3: 64-bit code */
/* the TLS slots (set_thread_area, 0201): after the TSS descriptors, not at
   Linux's 12..14 (those are TSS descriptors here) */
#define GDT_TLS         (8 + 2 * MAXCPU)
#define TLS_SEL(k)      ((uint16_t)(((GDT_TLS + (k)) << 3) | 3))
#define TSS_SEL         0x40

#define USER_TOP        0x0000800000000000  /* end of the lower half */
#define USER_STACK_TOP  0x00007FFFFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#define ARCH_OLD_DEV_T uint64_t                /* struct loop_info's devices (dev/loop.c) */
#define ARCH_MACHINE "x86_64"                /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE  62                      /* EM_X86_64: what programs must be */
#define ARCH_AUDIT   0xC000003E              /* AUDIT_ARCH_X86_64 */

#endif
