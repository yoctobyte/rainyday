/* drivers/gpu/kern: FreeBSD's threads, as the kernel side sees them, on
   the process's own (host/hc.h). Each host thread that enters the kernel
   side gets a struct thread of its own (curthread, thread-local), in one
   struct proc (proc0, the driver); one struct pcpu for all of them (CPU 0:
   per-CPU data is not per CPU here; nothing in a process needs it to be).
   kthread_add makes a host thread; RFSTOPPED ones start at sched_add, as
   FreeBSD's. Priorities, binding and the scheduler's knobs: nothing. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/proc.h>
#include <sys/pcpu.h>
#include <sys/sched.h>
#include <sys/smp.h>
#include <sys/kthread.h>
#include <sys/unistd.h>
#include <sys/sysent.h>
#include <machine/stdarg.h>
#include "../host/hc.h"
#include "kern.h"

struct pcpu bsd_pcpu0;
struct pcpu *__pcpu = &bsd_pcpu0;
struct proc proc0;
extern struct vmspace vmspace0;         /* (kern/vm.c) */
static struct mtx sched_lock;           /* every thread's td_lock (thread_lock) */
static int next_tid = 100001;

int mp_ncpus = 1;
u_int mp_maxid = 0;
cpuset_t all_cpus;
int cold = 0;
int kdb_active = 0;
const char *panicstr;

static __thread struct thread *cur;

/* the driver's ABI: none of FreeBSD's (LinuxKPI's ioctl then finds the
   argument at LINUX_IOCTL_MIN_PTR, its remap of the copied-in buffer,
   rather than in a FreeBSD system call's arguments) */
static struct sysentvec no_abi = { .sv_name = "rainyday-driver", .sv_flags = SV_ABI_UNDEF };

struct pcpu *bsd_get_pcpu(void)
{
    return &bsd_pcpu0;
}

static void proc0_init(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    mtx_init(&sched_lock, "sched lock", NULL, MTX_SPIN | MTX_RECURSE);
    proc0.p_pid = 1;
    proc0.p_vmspace = &vmspace0;          /* (empty: kern/vm.c) */
    proc0.p_sysent = &no_abi;
    strlcpy(proc0.p_comm, "drm", sizeof proc0.p_comm);
    TAILQ_INIT(&proc0.p_threads);
    bsd_pcpu0.pc_cpuid = 0;
    bsd_pcpu0.pc_prvspace = &bsd_pcpu0;
    CPU_SETOF(0, &all_cpus);
}

static struct thread *thread_new(const char *name)
{
    /* aligned: lock words hold the owner with flags in its low 5 bits */
    struct thread *td = hc_aligned(64, sizeof *td + sizeof(struct bsd_tdx));
    if (!td)
        hc_panic("no memory for a thread");
    memset(td, 0, sizeof *td + sizeof(struct bsd_tdx));
    proc0_init();
    td->td_proc = &proc0;
    td->td_tid = atomic_fetchadd_int(&next_tid, 1);
    td->td_lock = &sched_lock;
    td->td_ucred = proc0.p_ucred;
    strlcpy(td->td_name, name ? name : "drm", sizeof td->td_name);
    return td;
}

struct bsd_tdx *bsd_tdx(struct thread *td)
{
    return (struct bsd_tdx *)(td + 1);
}

/* the calling host thread's: made the first time it is asked for (a host
   thread that calls into the kernel side: the main one, the server's) */
struct thread *bsd_curthread(void)
{
    if (!cur)
        cur = thread_new(NULL);
    return cur;
}

/* critical sections: there is no preemption to hold off */
void critical_enter_KBI(void) { curthread->td_critnest++; }
void critical_exit_KBI(void) { curthread->td_critnest--; }

void thread_lock_flags_(struct thread *td, int opts, const char *file, int line)
{
    (void)opts;
    __mtx_lock_spin_flags(&td->td_lock->mtx_lock, 0, file, line);
}

/* ---- kthreads ---- */

static void td_trampoline(void *arg)
{
    struct thread *td = arg;
    cur = td;
    bsd_tdx(td)->fn(bsd_tdx(td)->arg);
    kthread_exit();
}

static void start(struct thread *td)
{
    struct bsd_tdx *x = bsd_tdx(td);
    if (x->started)
        return;
    x->started = 1;
    if (hc_thread(td_trampoline, td) < 0)
        hc_panic("no thread");
}

int kthread_add(void (*func)(void *), void *arg, struct proc *p, struct thread **newtdp, int flags, int pages,
                const char *fmt, ...)
{
    char name[MAXCOMLEN + 1];
    va_list ap;
    (void)p;
    (void)pages;
    va_start(ap, fmt);
    vsnprintf(name, sizeof name, fmt, ap);
    va_end(ap);
    struct thread *td = thread_new(name);
    bsd_tdx(td)->fn = func;
    bsd_tdx(td)->arg = arg;
    if (newtdp)
        *newtdp = td;
    if (!(flags & RFSTOPPED))
        start(td);
    return 0;
}

int kproc_kthread_add(void (*func)(void *), void *arg, struct proc **procptr, struct thread **tdptr, int flags,
                      int pages, const char *procname, const char *fmt, ...)
{
    char name[MAXCOMLEN + 1];
    va_list ap;
    (void)procname;
    va_start(ap, fmt);
    vsnprintf(name, sizeof name, fmt, ap);
    va_end(ap);
    if (procptr)
        *procptr = &proc0;
    return kthread_add(func, arg, &proc0, tdptr, flags, pages, "%s", name);
}

void kthread_exit(void)
{
    /* (the struct thread stays: others may still name it; a driver's
       threads are few and long-lived) */
    for (;;)
        hc_wait(&bsd_tdx(curthread)->exited, 0, -1);
}

/* the thread lock held; dropped unless SRQ_HOLDTD (FreeBSD's) */
void sched_add(struct thread *td, int flags)
{
    start(td);
    if (!(flags & SRQ_HOLDTD))
        thread_unlock(td);
}

void sched_prio(struct thread *td, u_char prio) { td->td_priority = prio; }
void sched_bind(struct thread *td, int cpu) { (void)td; (void)cpu; }
void sched_unbind(struct thread *td) { (void)td; }
int sched_is_bound(struct thread *td) { (void)td; return 0; }
void sched_relinquish(struct thread *td) { (void)td; hc_yield(); }
void mi_switch(int flags) { (void)flags; thread_unlock(curthread); hc_yield(); }
int rtp_to_pri(struct rtprio *rtp, struct thread *td) { (void)rtp; (void)td; return 0; }

/* other threads and processes by number: none to find here */
struct thread *tdfind(lwpid_t tid, pid_t pid) { (void)tid; (void)pid; return NULL; }
struct proc *pfind(pid_t pid) { (void)pid; return NULL; }
void tdsignal(struct thread *td, int sig) { (void)td; (void)sig; }
void thread_reap_barrier(void) {}
struct proclist allproc = LIST_HEAD_INITIALIZER(allproc);
struct sx allproc_lock;
SX_SYSINIT(allproc_sx, &allproc_lock, "allproc");

int priv_check(struct thread *td, int priv) { (void)td; (void)priv; return 0; }

void panic(const char *fmt, ...)
{
    static char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    panicstr = b;
    hc_panic(b);
}
