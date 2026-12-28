/* Rainyday i686 address-space layout (PAE: 64-bit entries, 4 KiB and 2 MiB
   pages) and segment selectors. The lower 2 GiB a program's, the upper 2 the
   kernel's, as on ARM: the kernel maps 1.5 GiB of RAM (more is not used),
   and a program's address is never negative as a long. Included by both C
   and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KERNEL_LOW      0x80000000          /* the kernel's half */
#define DIRECT_MAP      0x80000000          /* physical memory from 0 maps here */
#define DIRECT_MAP_SIZE 0x60000000          /* 1.5 GiB of it */
#define VMALLOC_BASE    0xE0000000          /* kmalloc's large blocks */
#define VMALLOC_SIZE    0x10000000
#define IOMAP_BASE      0xF0000000          /* device memory */
#define IOMAP_SIZE      0x0C000000
#define KERNEL_VMA      0xFC000000          /* the kernel image: phys 0 maps here */
#define IMAGE_MAX       0x02000000          /* 32 MiB of it */
#define ARCH_IMAGE_OFFSET 0x100000          /* the image starts this far past it (linked for 1 MiB) */
#define RAM_BASE        0x0
#define RAM_SIZE        DIRECT_MAP_SIZE     /* the RAM the page allocator manages, at most */
#define ARCH_DIRECT_MAP_GROWS               /* the allocator's tables sized by the RAM there is */

/* Linux's GDT layout for i386: programs see the selectors */
#define GDT_TLS         6                   /* 3 entries: set_thread_area's */
#define KERNEL_CS       0x60
#define KERNEL_DS       0x68
#define USER_CS         0x73                /* 0x70 | RPL 3 */
#define USER_DS         0x7B
#define TSS_SEL         0x80                /* + 16 * cpu */
#define DF_TSS_SEL      0x88                /* + 16 * cpu: the double fault's */
#define SYSCALL_INT     0x80

#define USER_TOP        0x7FFFF000          /* (a page less than half: no address + 1 is the kernel's) */
#define USER_STACK_TOP  0x7FFFF000
#define USER_STACK_SIZE (8UL << 20)
#define ARCH_PIE_BASE   0x00400000
#define ARCH_ASLR_BITS  12                  /* 16 MiB (pages) */
#define ARCH_STACK_BITS 11                  /* 8 MiB */
#define USER_ILP32      1                   /* programs' long and pointers: 32 bits; 64-bit fields aligned to 4, as this compiler has them */

#define ARCH_OLD_DEV_T uint16_t                /* struct loop_info's devices (dev/loop.c) */
#define ARCH_MACHINE "i686"                  /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE  3                       /* EM_386 */
#define ARCH_GENERIC_STAT
#define ARCH_TCP_BUF (64 * 1024)             /* each way (tcp.c): the vmalloc area is 256 MiB */
#define ARCH_STAT64                          /* struct stat64 (syscall.c) */
#define ARCH_PAIRS_PACKED                    /* a call's 64-bit argument: the next two registers, odd or even */
#define ARCH_SIGRETURN_TRAMPOLINE            /* (the vDSO's: signal.c) */
#define ARCH_AUXV    vdso ? 32 : 1, vdso_sysinfo(p),      /* AT_SYSINFO (elf.c; else AT_IGNORE) */
#define ARCH_AUDIT   0x40000003              /* AUDIT_ARCH_I386 */

#endif
