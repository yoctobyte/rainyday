/* Rainyday riscv32 address-space layout: 4 KiB pages, Sv32: the lower 2 GiB a
   program's, the upper 2 the kernel's, whose half of the top table every
   address space shares; as arm's (the same even split). RAM past the
   window of 1.5 GiB is not used. Included by both C and assembly, so plain
   #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KERNEL_LOW      0x80000000          /* the kernel's half; RAM maps from here */
#define DIRECT_MAP_SIZE 0x60000000          /* 1.5 GiB of it at most */
#define VMALLOC_BASE    0xE0000000          /* kmalloc's large blocks */
#define VMALLOC_SIZE    0x10000000
#define IOMAP_BASE      0xF0000000          /* device memory */
#define IOMAP_SIZE      0x0C000000
#define KERNEL_VMA      0xFC000000          /* the kernel image: phys kernel_delta maps here */
#define IMAGE_MAX       0x02000000          /* 32 MiB (boot.S) */
#define ARCH_KERNEL_DELTA                   /* (the loader puts the image anywhere: boot.S's kernel_delta) */
#define ARCH_IMAGE_OFFSET 0                 /* the image starts at KERNEL_VMA itself */

/* RAM begins at another address on each board: found by boot.S from where
   the image is (within the first 128 MiB of RAM) */
#ifndef __ASSEMBLER__
extern unsigned long long ram_base;
#endif
#define RAM_BASE        ram_base
#define RAM_SIZE        DIRECT_MAP_SIZE     /* the RAM the page allocator manages, at most */
#define DIRECT_MAP      (KERNEL_LOW - ram_base)     /* (64 bits, modulo) */
#define ARCH_DIRECT_MAP_GROWS               /* the allocator's tables sized by the RAM there is */

#define USER_TOP        0x7FFFF000          /* (a page less than half: no address + 1 is the kernel's) */
#define USER_STACK_TOP  0x7FFFF000
#define USER_STACK_SIZE (8UL << 20)
#define ARCH_PIE_BASE   0x00400000
#define ARCH_ASLR_BITS  12                  /* 16 MiB (pages) */
#define ARCH_STACK_BITS 11                  /* 8 MiB */
#define USER_ILP32      1                   /* programs' long and pointers: 32 bits */

#define ARCH_HIBERNATE                       /* arch/riscv64/hibernate.c */
#define ARCH_SUSPEND                         /* and suspend to RAM, if the firmware can */
#define ARCH_HUGE_SHIFT 22                   /* huge pages of 4 MiB: an entry of the top table (mm.h) */
#define ARCH_PTE32                           /* page table entries of 32 bits (arch/common/vm.c) */
#define ARCH_IMAGE_TAKEN_OUT                 /* RAM below the image is used too: dtb.c */
#define ARCH_MACHINE "riscv32"               /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 243                      /* EM_RISCV */
#define ARCH_TCP_BUF (64 * 1024)             /* each way (tcp.c): the vmalloc area is 256 MiB */
#define ARCH_GENERIC_STAT                    /* struct semid64_ds and the like: asm-generic's (stat: statx alone) */
#define ARCH_PAIRS_PACKED                    /* a 64-bit argument in the next two registers, even or odd */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_AUDIT 0x400000F3                /* AUDIT_ARCH_RISCV32 */
#define ARCH_NO_STEP                         /* no single step: ptrace(PTRACE_SINGLESTEP) is EIO */
#define ARCH_NO_RESTORER                     /* struct sigaction has no sa_restorer */

#endif
