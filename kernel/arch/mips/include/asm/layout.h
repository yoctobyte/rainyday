/* Rainyday mips: address-space layout, 32 bits: 4 KiB pages; the lower 2 GiB a
   program's, then the CPU's own windows on the first 512 MiB of physical
   memory (KSEG0 cached, KSEG1 not), then 1 GiB of the kernel's mappings.
   RAM past the window is not used. Included by both C and assembly, so
   plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define DIRECT_MAP      0x80000000          /* KSEG0 */
#define DIRECT_MAP_SIZE 0x20000000
#define RAM_BASE        0x0
#define RAM_SIZE        DIRECT_MAP_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (the allocator's tables sized by the RAM there is) */
#define KERNEL_VMA      0x80100000          /* the image, where it is linked and loaded */
#define ARCH_IMAGE_OFFSET 0
#define ARCH_KERNEL_DELTA                   /* (boot.S's kernel_delta: 0x100000 always) */
#define ARCH_IMAGE_TAKEN_OUT                /* RAM below the image is used too: dtb.c */
#define VMALLOC_BASE    0xC0000000          /* kmalloc's large blocks */
#define VMALLOC_SIZE    0x20000000
#define IOMAP_BASE      0xE0000000          /* device memory */
#define IOMAP_SIZE      0x1F000000          /* (the debug unit has the last 14 MiB) */

#define USER_TOP        0x7FFF8000          /* (as Linux: no address + a 16-bit offset is the kernel's) */
#define USER_STACK_TOP  0x7FFF8000
#define USER_STACK_SIZE (8UL << 20)
#define ARCH_PAGE_COLOURS 8                  /* at most: a way of the data cache up to 32 KiB (mm.h, vm.c) */
#define ARCH_PIE_BASE   0x00400000
#define ARCH_ASLR_BITS  12                  /* 16 MiB (pages) */
#define ARCH_STACK_BITS 11                  /* 8 MiB */
#define USER_ILP32      1                   /* programs' long and pointers: 32 bits */

#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_MACHINE "mips"                  /* uname's machine */
#define ELF_MACHINE 8                        /* EM_MIPS */
#define ARCH_AUDIT 0x00000008                /* AUDIT_ARCH_MIPS */
#define ARCH_TLB_STALE_PAIRS                 /* the TLB may hold "not valid" pages, which must not lie beside a 2 MiB one (tlb.c) */
#define ARCH_NO_STEP                         /* no single step in the CPU */
#define ARCH_TCP_BUF (64 * 1024)             /* each way (tcp.c): the vmalloc area is 512 MiB */
#define ARCH_KSTACK_SIZE (24 * 1024)         /* (each call takes 16 bytes for its arguments, the registers more) */
#define ARCH_GENERIC_STAT
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_NR_BOUND 5120                   /* the calls' numbers are from 4000 on */

/* What MIPS numbers or lays out unlike everybody else. Most is changed at a
   call's entry and exit (abi.c); in the portable code: */
#define ARCH_OWN_ABI                         /* asm/abi.h: ioctl numbers, termios */
#define ARCH_OWN_NUMBERS                     /* asm/abi.h: errors, socket types */
#define ARCH_OWN_SIGNALS                     /* asm/signum.h: the signals' numbers are these inside too */
#define ARCH_STAT64                          /* struct stat64 (syscall.c) */
#define ARCH_OWN_STAT64                      /* asm/stat64.h: MIPS's */
#define ARCH_SIGSET_SIZE 16                  /* 128 signals (those past 64 are not there) */
#define ARCH_SIGINFO_SWAPPED                 /* si_code before si_errno */
#define ARCH_SIGACTION_FLAGS_FIRST           /* struct sigaction: flags, handler, mask; no restorer */
#define ARCH_NO_RESTORER
#define ARCH_SIGRETURN_TRAMPOLINE            /* a handler returns to code in its frame (signal.c) */
#define ARCH_STACK_T_SIZE_FIRST              /* stack_t: sp, size, flags */
#define ARCH_SOL_SOCKET 0xFFFF
#define ARCH_FLOCK_SYSID                     /* struct flock: a word before l_pid, four after */
#define ARCH_TIOCM_OWN                  /* TIOCM_CTS, CAR, RNG and DSR are other bits */
#define ARCH_RLIM32_INFINITY 0x7FFFFFFFu
#define ARCH_SKIP_ENOSYS                     /* (a call a tracer takes away: v0 had its number) */
#define ARCH_STATFS_FRSIZE_THIRD
#define ARCH_PAIRS_7                         /* fadvise64, sync_file_range: seven arguments */
#define ARCH_IPC_HIGH_LAST                   /* the times' upper halves (ipc.c) */

#endif
