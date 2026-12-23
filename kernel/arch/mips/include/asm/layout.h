/* Rainyday mips: address-space layout, 64 bits: 4 KiB pages, 3 levels, 39 bits
   for programs and as many for the kernel's mappings (a CPU has 40 at the
   least). All of memory is in a window of the CPU's (XKPHYS, cached); the
   image runs in the 32-bit one (CKSEG0), so that its addresses fit two
   instructions. Included by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define DIRECT_MAP      0x9800000000000000
#define ARCH_IMAGE_OFFSET 0
#define ARCH_KERNEL_DELTA                   /* (boot.S's kernel_delta: 0x200000 always) */
#define KERNEL_VMA      0xFFFFFFFF80200000
#define RAM_BASE        0x0
#define RAM_SIZE        0x0000010000000000  /* at most 1 TiB */
#define DIRECT_MAP_SIZE RAM_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (the allocator's tables sized by the RAM there is) */
#define VMALLOC_BASE    0xC000000000000000  /* kmalloc's large blocks: 256 GiB */
#define VMALLOC_SIZE    0x0000004000000000
#define IOMAP_BASE      0xC000004000000000  /* device memory: 128 GiB */
#define IOMAP_SIZE      0x0000002000000000

#define USER_TOP        0x0000008000000000
#define USER_STACK_TOP  0x0000007FFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#define ARCH_MACHINE "mips64"                /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 8                        /* EM_MIPS */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_AUDIT 0xC0000008                /* AUDIT_ARCH_MIPSEL64 */
#define ARCH_NO_STEP                         /* no single step in the CPU */
#define ARCH_NO_RESTORER                     /* struct sigaction has no sa_restorer */

#endif
