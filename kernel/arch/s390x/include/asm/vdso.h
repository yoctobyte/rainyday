/* Rainyday s390x: the vDSO's symbols, as Linux names them here (vdso.S has the
   code; vdso.c builds the ELF) */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

extern const char vdso_clock_gettime[], vdso_gettimeofday[], vdso_clock_getres[], vdso_rt_sigreturn[], vdso_getcpu[];

#define VDSO_VERSION "LINUX_2.6.29"
/* name, code, weak */
#define VDSO_SYMS \
    { "__kernel_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__kernel_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__kernel_clock_getres", vdso_clock_getres, 0 }, \
    { "__kernel_getcpu", vdso_getcpu, 0 }, \
    { "__kernel_rt_sigreturn", vdso_rt_sigreturn, 0 }

#endif
