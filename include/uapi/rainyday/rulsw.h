/* Rainyday: RULSW, NT processes on Rainyday (ticket 0083). The kernel
   forwards an NT process's system calls to one userland server, NOT
   (ticket 0084), over /dev/rulsw: a read gives the requests queued that
   fit (one at least: it waits for it), a write takes the whole replies
   in it (ticket 0156). NOT answers a call either with its NT status, or by
   asking the calling thread to run one Linux system call in its own
   context (a delegated call: NtWriteFile becomes write() on the
   client's own buffer); the result comes back as a new request with
   the same tag, and NOT answers again. Pointers in a call are the
   client's: NOT reads and writes them with process_vm_readv/writev.

   A process enters NT mode with prctl(PR_RULSW_ENTER) (the PE loader,
   once the image is mapped); exec leaves it. */
#ifndef RAINYDAY_UAPI_RULSW_H
#define RAINYDAY_UAPI_RULSW_H
#ifdef _KERNEL
#include <sys/types.h>
#else
#include <stdint.h>
#endif

#define RULSW_MAGIC        0x57534C52u  /* "RLSW" */
#define PR_RULSW_ENTER     0x52554C53   /* prctl: this process's system calls go to NOT from now on */

/* a call's nr beyond NT's own: int 0x2d, NT's debug service (arg: eax rcx rdx r8) */
#define RULSW_NR_DEBUG_SERVICE 0x2D0000
/* a CPU exception in the thread (arg: vector, error code, cr2); rip and
   rsp are where it happened. NOT answers RULSW_CONTINUE (to the
   process's exception dispatcher), or RULSW_DONE: the thread gets the
   Linux signal (the process dies) */
#define RULSW_NR_EXCEPTION     0x2D0001
/* not from the kernel: NOT starts a new thread on a syscall instruction
   with this in eax (its first call: NOT holds it while the thread is
   suspended, then sends it on to its start) */
#define RULSW_NR_THREAD_START  0x2D0002
/* the thread, on its way back to user mode after NOT's RULSW_INTERRUPT:
   NOT holds it (suspended), reads or sets its registers, ends it, or
   lets it go on (RULSW_DONE: its registers as they are) */
#define RULSW_NR_INTERRUPT     0x2D0003

/* kernel -> NOT */
#define RULSW_CALL   1                  /* an NT system call: nr, arg[0..3] (r10 rdx r8 r9), rsp, rip */
#define RULSW_RESULT 2                  /* the delegated Linux call asked for returned result */
#define RULSW_GONE   3                  /* the thread went (killed while waiting): forget the tag */

struct rulsw_req {
    uint32_t magic, kind;
    uint64_t tag;                       /* this thread's call: the reply names it */
    int32_t pid, tid;                   /* the process (tgid) and the thread */
    uint64_t nr;                        /* the NT system call's number (eax) */
    uint64_t arg[4];                    /* r10, rdx, r8, r9: the first four arguments */
    uint64_t rsp, rip;                  /* more arguments at rsp + 0x28 + 8*i (the ntdll stub's frame) */
    int64_t result;                     /* RULSW_RESULT: what the Linux call returned */
    uint64_t teb;                       /* the thread's gs base: its TEB (and through it the PEB) */
};

/* NOT -> kernel */
#define RULSW_DONE   1                  /* the call is over: status in rax */
#define RULSW_LINUX  2                  /* run Linux call nr with a[0..5] in the thread, then RULSW_RESULT */
#define RULSW_CONTINUE 3                /* the call is over: the thread goes on from the NT CONTEXT at a[0]
                                           (what its ContextFlags name: control, integer, segments (ignored),
                                           floating point) */
#define RULSW_GETCTX 4                  /* write the thread's state as an NT CONTEXT at a[0] (CONTEXT_FULL:
                                           where it is in the call: rip, rsp, rax as they are), then RULSW_RESULT
                                           (0 or -EFAULT) */
#define RULSW_THREAD 5                  /* a new thread of this process, in NT mode, starting from the CONTEXT
                                           at a[0], gs base a[1]; RULSW_RESULT: its tid, or -errno */
#define RULSW_SETCTX 6                  /* load the CONTEXT at a[0] (its flags' parts) into the thread, which
                                           stays in the call; RULSW_RESULT (0 or -EFAULT) */
#define RULSW_INTERRUPT 7               /* not an answer: tag is a thread (tid) of an NT process; it comes
                                           by with RULSW_NR_INTERRUPT on its way back to user mode (at the
                                           latest at the next tick; after the call it is in, if in one) */

struct rulsw_rep {
    uint32_t magic, kind;
    uint64_t tag;
    uint64_t status;                    /* RULSW_DONE: the call's result, rax (an NTSTATUS, or win32k's 64-bit values) */
    uint64_t nr;                        /* RULSW_LINUX: the Linux x86-64 call */
    uint64_t a[6];
};

#endif
