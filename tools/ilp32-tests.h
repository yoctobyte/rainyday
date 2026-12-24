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
