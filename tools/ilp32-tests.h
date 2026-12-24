/* Rainyday: included before each unit test built for a 32-bit arch
   (tools/units.sh). The tests make some calls by number, with 64-bit types:
   here the numbers are those whose ids and offsets are wide (as the C library
   takes them), and every argument is one register, a long. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <features.h>
#include <stdint.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef __mips__                        /* (its ids were always 32 bits) */
#undef SYS_setresuid
#undef SYS_setresgid
#undef SYS_getgroups
#undef SYS_setgroups
#endif
#undef SYS_fstat
#undef SYS_sendfile
#ifndef __mips__
#define SYS_setresuid __NR_setresuid32
#define SYS_setresgid __NR_setresgid32
#define SYS_getgroups __NR_getgroups32
#define SYS_setgroups __NR_setgroups32
#endif
#define SYS_fstat     __NR_fstat64
#define SYS_sendfile  __NR_sendfile64
#if defined __i386__ || defined __mips__                         /* (it still has the first ones too) */
#undef SYS_getrlimit
#undef SYS_select
#undef SYS_mmap
#endif
#if defined __mips__
#undef SYS_getrlimit
#define SYS_getrlimit __NR_getrlimit
#elif !defined SYS_getrlimit
#define SYS_getrlimit __NR_ugetrlimit
#endif
#ifndef SYS_select
#define SYS_select    __NR__newselect
#endif

#define SYS_mmap      __NR_mmap2         /* (its offset in pages: the tests pass 0) */

#if defined __riscv                     /* (the newest table: ids always wide, time always 64 bits, no old calls) */
#undef SYS_setresuid
#undef SYS_setresgid
#undef SYS_getgroups
#undef SYS_setgroups
#undef SYS_fstat
#undef SYS_getrlimit
#undef SYS_select
#define SYS_setresuid __NR_setresuid
#define SYS_setresgid __NR_setresgid
#define SYS_getgroups __NR_getgroups
#define SYS_setgroups __NR_setgroups
#define SYS_futex     __NR_futex_time64
#define SYS_ppoll     __NR_ppoll_time64
#define SYS_pselect6  __NR_pselect6_time64
#define SYS_clock_gettime __NR_clock_gettime64
#define SYS_clock_getres __NR_clock_getres_time64
#define SYS_clock_settime __NR_clock_settime64
#define SYS_clock_nanosleep __NR_clock_nanosleep_time64
#define SYS_timer_settime __NR_timer_settime64
#define SYS_timer_gettime __NR_timer_gettime64
#define SYS_utimensat __NR_utimensat_time64
#define SYS_timerfd_settime __NR_timerfd_settime64
#define SYS_timerfd_gettime __NR_timerfd_gettime64
#define SYS_mq_timedsend __NR_mq_timedsend_time64
#define SYS_mq_timedreceive __NR_mq_timedreceive_time64
#define SYS_sched_rr_get_interval __NR_sched_rr_get_interval_time64
#define SYS_rt_sigtimedwait __NR_rt_sigtimedwait_time64
#define SYS_recvmmsg  __NR_recvmmsg_time64
#define SYS_semtimedop __NR_semtimedop_time64
#endif

#define A_(x) ((long)(x))
#ifdef __mips__                         /* (a number written out in a test: everybody's, from 424 on) */
#define N_(n) ((n) < 4000 ? (n) + 4000 : (n))
#else
#define N_(n) (n)
#endif
#define S0_(n) syscall(N_(n))
#define S1_(n, a) syscall(N_(n), A_(a))
#define S2_(n, a, b) syscall(N_(n), A_(a), A_(b))
#define S3_(n, a, b, c) syscall(N_(n), A_(a), A_(b), A_(c))
#define S4_(n, a, b, c, d) syscall(N_(n), A_(a), A_(b), A_(c), A_(d))
#define S5_(n, a, b, c, d, e) syscall(N_(n), A_(a), A_(b), A_(c), A_(d), A_(e))
#define S6_(n, a, b, c, d, e, f) syscall(N_(n), A_(a), A_(b), A_(c), A_(d), A_(e), A_(f))
#define SN_(z, a, b, c, d, e, f, m, ...) m
#define syscall(...) SN_(__VA_ARGS__, S6_, S5_, S4_, S3_, S2_, S1_, S0_, 0)(__VA_ARGS__)
