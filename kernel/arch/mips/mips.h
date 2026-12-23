/* Rainyday mips: coprocessor 0's registers, for this directory (MIPS64
   Architecture For Programmers, volume III). */
#ifndef RAINYDAY_ARCH_MIPS_H
#define RAINYDAY_ARCH_MIPS_H

#define C0_INDEX    $0
#define C0_ENTRYLO0 $2
#define C0_ENTRYLO1 $3
#define C0_CONTEXT  $4
#define C0_PAGEMASK $5
#define C0_WIRED    $6
#define C0_BADVADDR $8
#define C0_COUNT    $9
#define C0_ENTRYHI  $10
#define C0_COMPARE  $11
#define C0_STATUS   $12
#define C0_CAUSE    $13
#define C0_EPC      $14
#define C0_PRID     $15
#define C0_EBASE    $15, 1
#define C0_CONFIG   $16
#define C0_CONFIG1  $16, 1
#define C0_CONFIG3  $16, 3

#define ST_IE   0x00000001
#define ST_EXL  0x00000002
#define ST_ERL  0x00000004
#define ST_UM   0x00000010              /* user mode */
#define ST_UX   0x00000020              /* 64-bit addresses: programs', the supervisor's, the kernel's */
#define ST_SX   0x00000040
#define ST_KX   0x00000080
#define ST_IM   0x0000FF00              /* the interrupt lines let through */
#define ST_BEV  0x00400000              /* the firmware's vectors */
#define ST_FR   0x04000000              /* 32 floating-point registers of 64 bits */
#define ST_CU0  0x10000000
#define ST_CU1  0x20000000              /* the floating-point unit on */
/* the kernel's, and a program's (before the exception's EXL) */
#define ST_KERNEL (ST_CU0 | ST_CU1 | ST_FR | ST_KX | ST_SX | ST_UX)

/* the TLB's page sizes (PageMask) */
#define PM_4K   0
#define PM_1M   0x001FE000              /* (a pair of them: 2 MiB) */
#endif
