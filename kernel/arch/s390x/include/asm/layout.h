/* Rainyday s390x address-space layout. The kernel has an address space of its
   own (the home space, CR13), a program another (the primary, CR1): no
   address of one means anything in the other. The kernel's: all of memory
   from DIRECT_MAP on, the image there too; at 0 and LOWCORE this CPU's
   prefix pages. Included by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define DIRECT_MAP      0x0010000000000000  /* 4 TiB (a region-second entry's) */
#define DIRECT_MAP_HI   0x0010              /* (its highest 16 bits) */
#define ARCH_IMAGE_OFFSET 0
#define ARCH_KERNEL_DELTA                   /* (boot.S's kernel_delta: 0x10000 always) */
#define KERNEL_VMA      0x0010000000010000  /* the image, in the direct map at its own address */
#define RAM_BASE        0x0
#define RAM_SIZE        0x0000040000000000
#define DIRECT_MAP_SIZE RAM_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (it does not, but the allocator's tables are sized by the RAM there is) */
#define VMALLOC_BASE    0x0010040000000000  /* kmalloc's large blocks: 1 TiB */
#define VMALLOC_SIZE    0x0000010000000000
#define IOMAP_BASE      0x0010080000000000
#define IOMAP_SIZE      0x0000001000000000
#define LOWCORE         0x70000             /* real 0 and 0x1000, written here (asm/smp.h) */
#define LOWCORE_HI      0x7                 /* (the 16 bits above its lowest 16) */

#define USER_TOP        0x0000040000000000  /* 4 TiB: three levels of tables, as Linux gives a program first */
#define USER_STACK_TOP  0x000003FFFFFFF000
#define USER_STACK_SIZE (8UL << 20)
/* a program's base at two thirds of it, that and the mmap area random by 256 GiB each */
#define ARCH_PIE_BASE   0x000002AAAAAAA000
#define ARCH_ASLR_BITS  26

#define ARCH_KSTACK_SIZE (32 * 1024)         /* (each call takes 160 bytes for the registers) */
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_OLD_DEV_T uint16_t                /* struct loop_info's devices (dev/loop.c) */
#define ARCH_MACHINE "s390x"                 /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 22                       /* EM_S390 */
#define ARCH_GENERIC_STAT                    /* semid64_ds and the like: asm-generic's */
#define ARCH_S390_ABI                        /* its own struct stat, struct statfs, mmap's arguments, clone's order */
#define ARCH_HASH64                          /* an ELF hash table's words are 64 bits */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_FADV_LAST2 6                    /* POSIX_FADV_DONTNEED, NOREUSE are 6 and 7 (4 and 5 elsewhere) */
#define ARCH_SKIP_ENOSYS                     /* (a call a tracer takes away: register 2 had its number) */
#define ARCH_AUDIT 0x80000016                /* AUDIT_ARCH_S390X */

#endif
