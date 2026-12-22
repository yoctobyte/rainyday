/* Rainyday loongarch64: the vDSO's symbols, as Linux names them here (vdso.S has
   the code; vdso.c builds the ELF) */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

extern const char vdso_clock_gettime[], vdso_gettimeofday[], vdso_clock_getres[], vdso_rt_sigreturn[],
                  vdso_getcpu[];

#define VDSO_VERSION "LINUX_5.10"
/* name, code, weak */
#define VDSO_SYMS \
    { "__vdso_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__vdso_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__vdso_clock_getres", vdso_clock_getres, 0 }, \
    { "__vdso_rt_sigreturn", vdso_rt_sigreturn, 0 }, \
    { "__vdso_getcpu", vdso_getcpu, 0 }

#endif
