/* Rainyday arm (ARMv7 with LPAE) address-space layout: 4 KiB pages, 32-bit
   addresses, the lower 2 GiB a program's (TTBR0), the upper 2 the kernel's
   (TTBR1). An even split, not 3:1: it lets the kernel map 1.5 GiB of RAM,
   and a program's address is never negative as a long. RAM past that window
   is not used. Included by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KERNEL_LOW      0x80000000          /* the kernel's half; RAM maps from here */
#define DIRECT_MAP_SIZE 0x60000000          /* 1.5 GiB of it at most */
#define VMALLOC_BASE    0xE0000000          /* kmalloc's large blocks */
#define VMALLOC_SIZE    0x10000000
#define IOMAP_BASE      0xF0000000          /* device memory */
#define IOMAP_SIZE      0x0C000000
#define KERNEL_VMA      0xFC000000          /* the kernel image: phys kernel_delta maps here */
#define IMAGE_MAX       0x02000000          /* 32 MiB (boot.S's tables for it) */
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

#ifndef ARCH_MACHINE                         /* (armv6 has its own) */
#define ARCH_MACHINE "armv7l"                /* uname's machine */
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_GPIO_KEYS                       /* common/gpio_keys.c: a power button on a PL061 */
#define ARCH_SUSPEND                         /* and suspend to RAM, if the firmware can */
#define ARCH_PLATFORM "v7l"                  /* AT_PLATFORM: musl chooses its atomics by it */
#endif
#define ELF_MACHINE 40                       /* EM_ARM */
#define ARCH_GENERIC_STAT
#define ARCH_NO_STEP                         /* no single step in the CPU: ptrace(PTRACE_SINGLESTEP) is EIO */
#define ARCH_TCP_BUF (64 * 1024)             /* each way (tcp.c): the vmalloc area is 256 MiB */
#define ARCH_OLD_DEV_T uint16_t                /* struct loop_info's devices (dev/loop.c) */
#define ARCH_STAT64                          /* struct stat64 (syscall.c) */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_IMAGE_TAKEN_OUT                 /* RAM below the image is used too: dtb.c */
#define ARCH_TTY_NAME "ttyAMA0"              /* another node for ttyS0 */
#define ARCH_AUDIT 0x40000028                /* AUDIT_ARCH_ARM */
#ifndef __ASSEMBLER__
unsigned long long arch_hwcap2(void);
#endif
#define ARCH_HWCAP2 arch_hwcap2()
#define ARCH_SIGRETURN_TRAMPOLINE            /* a handler without sa_restorer returns to SIGRETURN_CODE (signal.c) */
#define SIGRETURN_CODE 0xFFFF0500u           /* (in kuser.S's page) */

#endif
