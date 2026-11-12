/* Gibux x86-64 address-space layout and segment selectors. Included by both
   C and assembly, so plain #defines only. */
#ifndef GIBUX_ARCH_X86_64_LAYOUT_H
#define GIBUX_ARCH_X86_64_LAYOUT_H

#define KERNEL_VMA      0xFFFFFFFF80000000  /* the kernel image: phys 0 maps here */
#define DIRECT_MAP      0xFFFF800000000000  /* all physical memory maps here */
#define DIRECT_MAP_SIZE 0x100000000         /* 4 GiB, set up by boot.S */
#define VMALLOC_BASE    0xFFFFC00000000000  /* kmalloc's large blocks: PML4 slot 384 */
#define VMALLOC_SIZE    0x0000008000000000  /* one PML4 slot, 512 GiB */

/* GDT order is fixed by SYSCALL/SYSRET: STAR[47:32] = KERNEL_CS (SS = +8),
   STAR[63:48] = KERNEL_DS, so SYSRET loads SS = +8, CS = +16. */
#define KERNEL_CS       0x08
#define KERNEL_DS       0x10
#define USER_DS         0x1B                /* 0x18 | RPL 3 */
#define USER_CS         0x23                /* 0x20 | RPL 3 */
#define TSS_SEL         0x28

#define USER_TOP        0x0000800000000000  /* end of the lower half */
#define USER_STACK_TOP  0x00007FFFFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#endif
