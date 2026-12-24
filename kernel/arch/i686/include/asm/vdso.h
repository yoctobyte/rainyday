/* Rainyday i686: the vDSO's symbols, as Linux names them here
   (arch/common/vdso32.c has the code; the portable vdso.c builds the ELF).
   __kernel_vsyscall is AT_SYSINFO's: glibc makes its system calls through it
   whenever there is a vDSO, without a look whether it was given. The
   signal returns likewise: glibc gives no restorer then (signal.c). */
#ifndef RAINYDAY_ASM_VDSO_H
#define RAINYDAY_ASM_VDSO_H

#ifndef VDSO_CODE
extern const char vdso_clock_gettime[], vdso_clock_gettime64[], vdso_gettimeofday[], vdso_clock_getres[], vdso_time[], vdso_syscall[], vdso_sigreturn[], vdso_rt_sigreturn[];
#endif

#define VDSO_VERSION "LINUX_2.6"
#define VDSO_TIME

#define VDSO_LFENCE 2                   /* (vvar.mode) the CPU has it: SSE2 */
int cpu_has_sse2(void);
#define VDSO_MODE (cpu_has_sse2() ? 1 | VDSO_LFENCE : 1)


#define VDSO_SYMS \
    { "__kernel_vsyscall", vdso_syscall, 0 }, \
    { "__kernel_sigreturn", vdso_sigreturn, 0 }, \
    { "__kernel_rt_sigreturn", vdso_rt_sigreturn, 0 }, \
    { "__vdso_clock_gettime", vdso_clock_gettime, 0 }, \
    { "__vdso_clock_gettime64", vdso_clock_gettime64, 0 }, \
    { "__vdso_gettimeofday", vdso_gettimeofday, 0 }, \
    { "__vdso_clock_getres", vdso_clock_getres, 0 }, \
    { "__vdso_time", vdso_time, 0 }

#endif
