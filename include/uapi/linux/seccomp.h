/* Rainyday uapi: <linux/seccomp.h>, system call filtering (kernel/seccomp.c):
   the seccomp(2) operations and flags, a filter's return values, and the
   data a filter sees. Numbers and layouts are Linux's (facts of its ABI, see
   PROVENANCE.md); the words are ours. Only what Rainyday implements is defined;
   the rest is named in comments, so needing it fails at compile time. */
#ifndef RAINYDAY_UAPI_LINUX_SECCOMP_H
#define RAINYDAY_UAPI_LINUX_SECCOMP_H

#include <linux/types.h>

/* prctl(PR_SET_SECCOMP) modes, and /proc/PID/status's Seccomp: */
#define SECCOMP_MODE_DISABLED 0
#define SECCOMP_MODE_STRICT   1
#define SECCOMP_MODE_FILTER   2

/* seccomp(2) operations */
#define SECCOMP_SET_MODE_STRICT  0
#define SECCOMP_SET_MODE_FILTER  1
#define SECCOMP_GET_ACTION_AVAIL 2
#define SECCOMP_GET_NOTIF_SIZES  3

/* SECCOMP_SET_MODE_FILTER flags */
#define SECCOMP_FILTER_FLAG_TSYNC       (1UL << 0)
#define SECCOMP_FILTER_FLAG_LOG         (1UL << 1)
#define SECCOMP_FILTER_FLAG_SPEC_ALLOW  (1UL << 2)
#define SECCOMP_FILTER_FLAG_TSYNC_ESRCH (1UL << 4)
/* not in Rainyday: user notification -- SECCOMP_FILTER_FLAG_NEW_LISTENER
   (bit 3), SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV (bit 5),
   SECCOMP_RET_USER_NOTIF, struct seccomp_notif, seccomp_notif_resp and
   seccomp_notif_addfd, and the SECCOMP_IOCTL_NOTIF_* calls */

/* what a filter returns: an action (the high 16 bits; the most severe of all
   the filters wins) and its data */
#define SECCOMP_RET_KILL_PROCESS 0x80000000U
#define SECCOMP_RET_KILL_THREAD  0x00000000U
#define SECCOMP_RET_KILL         SECCOMP_RET_KILL_THREAD
#define SECCOMP_RET_TRAP         0x00030000U    /* SIGSYS */
#define SECCOMP_RET_ERRNO        0x00050000U    /* data: the errno */
#define SECCOMP_RET_TRACE        0x7ff00000U    /* to the tracer; data: its message */
#define SECCOMP_RET_LOG          0x7ffc0000U
#define SECCOMP_RET_ALLOW        0x7fff0000U
#define SECCOMP_RET_ACTION_FULL  0xffff0000U
#define SECCOMP_RET_ACTION       0x7fff0000U
#define SECCOMP_RET_DATA         0x0000ffffU

/* what a filter reads (BPF_LD | BPF_W | BPF_ABS at these offsets) */
struct seccomp_data {
    int nr;                             /* the system call's number */
    __u32 arch;                         /* AUDIT_ARCH_* (<linux/audit.h>) */
    __u64 instruction_pointer;
    __u64 args[6];
};

/* SECCOMP_GET_NOTIF_SIZES's answer (the notification structures' sizes,
   though Rainyday has no listener to use them with) */
struct seccomp_notif_sizes {
    __u16 seccomp_notif;
    __u16 seccomp_notif_resp;
    __u16 seccomp_data;
};

#endif
