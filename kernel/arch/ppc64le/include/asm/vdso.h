/* Rainyday ppc64le: what the vDSO gives here (vdso.S), Linux's names */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

extern const char vdso_clock_gettime[], vdso_gettimeofday[], vdso_clock_getres[], vdso_time[], vdso_rt_sigreturn[],
                  vdso_getcpu[];

#define VDSO_VERSION "LINUX_2.6.15"
/* name, code, weak */
#define VDSO_SYMS \
    { "__kernel_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__kernel_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__kernel_clock_getres", vdso_clock_getres, 0 }, \
    { "__kernel_time", vdso_time, 0 }, \
    { "__kernel_sigtramp_rt64", vdso_rt_sigreturn, 0 }, \
    { "__kernel_getcpu", vdso_getcpu, 0 }

#endif
