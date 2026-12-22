/* Rainyday x86-64: the vDSO's symbols, as Linux names them here (vdso.S has
   the code; vdso.c builds the ELF) */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

extern const char vdso_clock_gettime[], vdso_gettimeofday[], vdso_time[];

#define VDSO_VERSION "LINUX_2.6"
/* name, code, weak */
#define VDSO_SYMS \
    { "__vdso_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__vdso_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__vdso_time", vdso_time, 0 }, \
    { "clock_gettime", vdso_clock_gettime, 1 }, \
    { "gettimeofday", vdso_gettimeofday, 1 }, \
    { "time", vdso_time, 1 }

#endif
