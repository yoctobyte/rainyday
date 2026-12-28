/* Rainyday uapi: <linux/audit.h>, only the architecture tags a seccomp filter
   compares seccomp_data.arch with (an ELF machine number, 64-bit and little
   endian flags). Rainyday has no audit subsystem: the rest of Linux's header
   (audit netlink messages, rule structures) is not defined. Numbers are
   Linux's (facts of its ABI, see PROVENANCE.md). */
#ifndef RAINYDAY_UAPI_LINUX_AUDIT_H
#define RAINYDAY_UAPI_LINUX_AUDIT_H

#define __AUDIT_ARCH_64BIT 0x80000000
#define __AUDIT_ARCH_LE    0x40000000

#define AUDIT_ARCH_X86_64  (62 | __AUDIT_ARCH_64BIT | __AUDIT_ARCH_LE)     /* EM_X86_64 */
#define AUDIT_ARCH_AARCH64 (183 | __AUDIT_ARCH_64BIT | __AUDIT_ARCH_LE)    /* EM_AARCH64 */
#define AUDIT_ARCH_ARM     (40 | __AUDIT_ARCH_LE)                          /* EM_ARM */
#define AUDIT_ARCH_RISCV64 (243 | __AUDIT_ARCH_64BIT | __AUDIT_ARCH_LE)    /* EM_RISCV */
#define AUDIT_ARCH_RISCV32 (243 | __AUDIT_ARCH_LE)                         /* EM_RISCV */
#define AUDIT_ARCH_LOONGARCH64 (258 | __AUDIT_ARCH_64BIT | __AUDIT_ARCH_LE)        /* EM_LOONGARCH */
#define AUDIT_ARCH_PPC64LE (21 | __AUDIT_ARCH_64BIT | __AUDIT_ARCH_LE)     /* EM_PPC64 */
#define AUDIT_ARCH_S390X   (22 | __AUDIT_ARCH_64BIT)                       /* EM_S390 */
#define AUDIT_ARCH_MIPS    8                                               /* EM_MIPS */
#define AUDIT_ARCH_I386    (3 | __AUDIT_ARCH_LE)                           /* EM_386 */
#define AUDIT_ARCH_XTENSA  94                                              /* EM_XTENSA */

#endif
