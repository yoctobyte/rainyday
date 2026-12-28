/* Rainyday ppc64le address-space layout: the radix tree, 4 KiB pages, 4
   levels, 47 bits for a program. The image runs in the direct map (its
   addresses work with translation off too, which ignores the top 4 bits).
   Included by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define DIRECT_MAP      0xC000000000000000
#define ARCH_IMAGE_OFFSET 0
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_KERNEL_DELTA                   /* (boot.S's kernel_delta: 0x400000 always) */
#define KERNEL_VMA      0xC000000000400000  /* the image, where firmware puts it */
#define RAM_BASE        0x0
#define RAM_SIZE        0x0000008000000000  /* 512 GiB */
#define DIRECT_MAP_SIZE RAM_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (the allocator's tables sized by the RAM there is) */
#define VMALLOC_BASE    0xC000800000000000  /* kmalloc's large blocks: 16 TiB */
#define VMALLOC_SIZE    0x0000100000000000
#define IOMAP_BASE      0xC000C00000000000  /* device memory: 1 TiB */
#define IOMAP_SIZE      0x0000010000000000

#define USER_TOP        0x0000800000000000
#define USER_STACK_TOP  0x00007FFFFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#define ARCH_OLD_DEV_T uint64_t                /* struct loop_info's devices (dev/loop.c) */
#define ARCH_MACHINE "ppc64le"               /* uname's machine */
#define ELF_MACHINE 21                       /* EM_PPC64 */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_AUDIT 0xC0000015                /* AUDIT_ARCH_PPC64LE */
#define ARCH_KSTACK_SIZE (24 * 1024)         /* (each call takes 32 bytes more than elsewhere at least, the registers 1.5 KiB:
                                                TCP to itself over lo went past 16) */
#define ARCH_TTY_NAME "hvc0"                   /* another node for ttyS0 */
#define ARCH_PPC_ABI                         /* mlockall's flags, the order in shmid64_ds */
#define ARCH_SKIP_ENOSYS                     /* (a call a tracer takes away: ptrace.c) */
#define ARCH_OWN_ABI                         /* asm/abi.h: ioctl numbers, termios, socket options */


/* AT_HWCAP2, and the caches' lines (AT_DCACHEBSIZE, AT_ICACHEBSIZE) */
#define ARCH_HWCAP2 arch_hwcap2()
#define ARCH_AUXV 19, 128, 20, 128,
#ifndef __ASSEMBLER__
unsigned long arch_hwcap2(void);        /* cpuinfo.c */
#endif

#endif
