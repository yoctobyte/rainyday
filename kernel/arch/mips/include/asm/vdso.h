/* Rainyday mips: the vDSO's symbols, as Linux names them here (arch/common/vdso32.c
   and asm/vdso32.h have the code; the portable vdso.c builds the ELF) */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

#ifndef VDSO_CODE
extern const char vdso_clock_gettime[], vdso_clock_gettime64[], vdso_gettimeofday[], vdso_clock_getres[], vdso_rt_sigreturn[];
#endif

#define VDSO_VERSION "LINUX_2.6"

#define VDSO_SYMS \
    { "__vdso_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__vdso_clock_gettime64", vdso_clock_gettime64, 0 }, \
    { "__vdso_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__vdso_clock_getres", vdso_clock_getres, 0 }, \
    { "__vdso_rt_sigreturn", vdso_rt_sigreturn, 0 }

#endif
