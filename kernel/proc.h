/* Rainyday: processes, the scheduler, signals. */
#ifndef RAINYDAY_PROC_H
#define RAINYDAY_PROC_H

#include <stdint.h>
#include "config.h"
#include <stddef.h>
#include "fs.h"
#include "asm/thread.h"

struct ns;

#include "asm/layout.h"
#ifdef ARCH_KSTACK_SIZE                 /* (asm/layout.h) */
#define KSTACK_SIZE ARCH_KSTACK_SIZE
#else
#define KSTACK_SIZE (16 * 1024)
#endif
/* the lowest word of a kernel stack (Linux's STACK_END_MAGIC): checked at
   each syscall's end and each switch away; changed, the stack overflowed
   into what lies below (the FPU's area, then another block): a panic now,
   not corruption found later */
#define KSTACK_MAGIC 0x57AC6E5D57AC6E5DULL
void kstack_check(struct proc *p);
#ifdef CONFIG_MMU
#define NFILE       (1 << 20)   /* descriptors a table can grow to: RLIMIT_NOFILE's ceiling */
#else
#define NFILE       1024
#endif
#define NFILE_FIRST 64          /* what it starts with */
#define NFILE_HARD  (NFILE < 4096 ? NFILE : 4096)       /* RLIMIT_NOFILE's hard limit at boot, as Linux's */
extern int sysctl_nr_open;              /* fs.nr_open (procfs.c): NFILE or less */
#define NRLIMIT     16
#define READ_IMPLIES_EXEC 0x0400000   /* personality(2): PROT_READ means PROT_EXEC too (mmap, mprotect, the stack) */
#define PER_CLEAR_ON_SETID 0x0740000  /* personality(2): READ_IMPLIES_EXEC, ADDR_NO_RANDOMIZE,
                                           ADDR_COMPAT_LAYOUT, MMAP_PAGE_ZERO */
#define NPROC       CONFIG_NPROC  /* the profile's size (Makefile default 128) */
#define NSIG        64

#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4

struct mm;
struct futex_q {                /* a futex key, and the bits it waits for */
    struct mm *mm;              /* 0: shared, addr is physical */
    uint64_t addr;
    uint32_t bitset;
};

struct vma {
    uint64_t start, end;        /* page-aligned, end exclusive */
    int prot;
    int shared;                 /* MAP_SHARED: writes reach the file, fork shares */
    struct inode *ip;           /* a mapped file (held), or 0 */
    struct file *file;          /* device memory (VMA_IO) a gated device's: its file, held, so the
                                   device stays its driver's while mapped (0053), or 0 */
    uint64_t off;               /* the file offset at start */
    int flags;                  /* VMA_*: madvise's and mseal's marks */
    int mpol;                   /* mbind's memory policy (numa.c) */
    uint64_t mpol_nodes;        /* and its mask as given (nodes 0..63) */
    struct vma *next;           /* the process's list (in no order: walk it freely) */
    struct vma *prev;           /* (mm/vma.c's: unlinking without a walk) */
    struct vma *tl, *tr;        /* the tree by start (mm/vma.c; ticket 0045) */
    int th, in_tree;            /* its height there; empty regions (the heap before brk) are not in it */
};

#define VMA_DONTFORK   1        /* not in a fork's child */
#define VMA_WIPEONFORK 2        /* in the child, but zeroed */
#define VMA_DONTDUMP   4        /* left out of a core dump */
#define VMA_SEALED     8        /* mseal: never unmapped, moved or reprotected */
#define VMA_IO        16        /* device memory (a framebuffer): off is its physical address */
#define VMA_NOWRITE   32        /* never writable: a shared map of a file not open for writing,
                                   a sealed memfd, SHM_RDONLY, a device opened read-only */
#define VMA_NOEXEC    64        /* never executable: a file on a noexec mount */
#define VMA_WC       128        /* with VMA_IO: write-combining (a framebuffer, VRAM), not uncached */
#define VMA_HUGE     256        /* madvise(MADV_HUGEPAGE): 2 MiB pages wanted (also with thp "madvise") */
#define VMA_NOHUGE   512        /* madvise(MADV_NOHUGEPAGE): 4 KiB pages only */
#define VMA_LOCKED  1024        /* mlock: its pages never put out to swap (mm/swap.c) */
#define VMA_GROWSDOWN 2048      /* MAP_GROWSDOWN: a fault just below takes it down (uvm_grow_down) */
#define MAX_MAP_COUNT 65530     /* regions per process (Linux's vm.max_map_count default):
                                   they are kernel memory, and ways to hold a page (ticket 0018) */
extern int max_map_count;       /* /proc/sys/vm/max_map_count (root sets it; Debian's systemd: 1048576) */

struct file;
struct inode;
struct window;
struct trapframe;

#define JOB_STOPPED   1
#define JOB_CONTINUED 2

enum proc_state { P_UNUSED, P_EMBRYO, P_RUNNABLE, P_RUNNING, P_SLEEPING, P_ZOMBIE, P_STOPPED };

/* struct sigaction as the kernel sees it (rt_sigaction) */
struct k_sigaction {
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
};

#define SIG_DFL 0
#define SIG_IGN 1

#ifdef ARCH_OWN_SIGNALS
#include "asm/signum.h"
#else
#define SIGHUP   1
#define SIGINT   2
#define SIGQUIT  3
#define SIGILL   4
#define SIGTRAP  5
#define SIGABRT  6
#define SIGBUS   7
#define SIGFPE   8
#define SIGKILL  9
#define SIGUSR1  10
#define SIGSEGV  11
#define SIGUSR2  12
#define SIGPIPE  13
#define SIGALRM  14
#define SIGTERM  15
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define SIGTTIN  21
#define SIGTTOU  22
#define SIGURG   23
#define SIGXCPU  24
#define SIGXFSZ  25
#define SIGVTALRM 26
#define SIGPROF  27
#define SIGWINCH 28
#define SIGIO    29
#define SIGSYS   31

#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_RESTORER  0x04000000
#endif
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000

#define SIGBIT(s) (1ULL << ((s) - 1))

/* the parts of a process its threads share (CLONE_VM, CLONE_FILES, CLONE_SIGHAND) */
struct mm {
    int refs;
    uint64_t auxv[48];          /* the auxiliary vector exec gave it (/proc/PID/auxv) */
    int auxv_words;
    uint64_t env_start, env_end;  /* its environment strings (/proc/PID/environ) */
    uint64_t arg_start, arg_end;  /* its argument strings (/proc/PID/cmdline, read from there) */
    uint64_t pml4;              /* physical */
    struct vma *vmas;
    struct vma *root;           /* the same regions (not the empty ones) in a tree by start */
    int nvmas;                  /* how many there are in the list */
    struct vma *heap;           /* the brk region, grown by brk() */
    uint64_t brk;
    uint64_t mmap_base;         /* mappings are placed in gaps below this (top-down) */
    struct inode *exe;          /* the program it runs (held; ETXTBSY while it does) */
    struct mount *exe_mnt;      /* ... and the mount it was found on (/proc/PID/exe) */
    unsigned core_filter;       /* /proc/PID/coredump_filter, XORed with its default (coredump.h) */
    uint64_t stack_top;         /* the end of the main stack (randomized) */
    struct window *win;         /* no MMU: a fixed-address program's user window (window.h) */
    uint64_t stack_guard;       /* no MMU: the main stack's lowest words, a pattern checked (0: none) */
    uint64_t swap_gen;          /* mm/swap.c: the reclaim pass that last looked at it */
    uint64_t swap_hand;         /* mm/swap.c: where its clock looks next (0: from its start) */
    int lock_future;            /* mlockall(MCL_FUTURE): new regions VMA_LOCKED */
};

struct fdtable {
    int refs;
    int max;                    /* the entries there are: grown by doubling (fdtab_grow), never less */
    int next;                   /* no free one below it */
    struct file **files;        /* one block: these, cloexec, reserved. It moves as the table grows */
    uint8_t *cloexec;
    uint8_t *reserved;          /* a number promised, its file still to come
                                   (a DRM server's: dev/dri.c); no file */
};

void fdt_put(struct fdtable *t);
int fdtab_grow(struct fdtable *t, int fd);        /* fd has an entry: 0 or -ENOMEM */
int fdtab_find(struct fdtable *t, int lowest, int limit);    /* the lowest free one from lowest on, or -EMFILE, -ENOMEM */
void fdtab_clear(struct fdtable *t, int fd);      /* free again: no file (the caller has it), not promised */

struct sighand {
    int refs;
    struct k_sigaction act[NSIG + 1];
};

struct rtsig;

/* what a pending signal carries (siginfo_t's fields, as the code reads them) */
struct ksiginfo {
    int32_t code;               /* SI_USER 0, SI_KERNEL 0x80, SI_QUEUE -1, SI_TIMER -2, SI_TKILL -6, CLD_* .. */
    int32_t pid;                /* sender (or child); for SI_TIMER the timer id */
    int32_t uid;                /* sender's real uid; for SI_TIMER the overrun */
    int32_t status;             /* SIGCHLD: exit code or signal */
    uint64_t value;             /* sigqueue, timers: sigval */
    uint64_t addr;              /* faults: the address; SIGSYS: the call's */
    int32_t err;                /* si_errno (SIGSYS: the filter's data) */
    uint32_t arch;              /* SIGSYS: the call's architecture (status: its number) */
    int32_t vpid;               /* pid as the receiver's pid namespace numbered it when
                                   queued (the sender may be gone by the time it is read);
                                   0: translate pid when read */
};

#define SI_USER   0
#define SI_KERNEL 0x80
#define SI_QUEUE  (-1)
#ifndef SI_TIMER
#define SI_TIMER  (-2)
#endif
#define SI_TKILL  (-6)

struct proc {
    int pid;                    /* the thread id */
    int tgid;                   /* the process id: the first thread's pid */
#ifdef CONFIG_RULSW
    int rulsw;
    int rulsw_intr;                     /* NOT asked: stop by it on the way back to user mode */                  /* an NT thread: its system calls go to NOT (rulsw.c) */
#endif
    uint64_t clear_child_tid;   /* zeroed and futex-woken when the thread exits */
    uint64_t robust_head;       /* set_robust_list: its futexes, told when it dies */
    uint64_t set_child_tid;     /* CLONE_CHILD_SETTID: written by the child, first thing */
    /* ptrace (ptrace.c) */
    int tracer;                 /* the tracing thread's id; 0: not traced */
    int pt_flags;               /* PT_* */
    uint32_t pt_opts;           /* PTRACE_O_* */
    uint64_t pt_msg;            /* PTRACE_GETEVENTMSG */
    int pt_stopped, pt_kind;    /* in a ptrace-stop, and which (PTS_*) */
    int pt_status, pt_reported; /* the wait status of the stop; told to the tracer */
    int pt_resume, pt_data;     /* the tracer's go, and the signal it lets through */
    int pt_sig, pt_si_set;      /* a signal-delivery-stop's signal; SETSIGINFO done */
    struct ksiginfo pt_si;      /* and its siginfo */
    uint64_t orig_nr;           /* the syscall number (-1: not in one) */
    uint64_t pt_dr[8];          /* the debug registers, as PEEKUSER sees them */
    int pgid, sid;
    enum proc_state state;
    struct proc *parent;
    char name[16];

    /* kernel side */
    uint8_t *kstack;            /* KSTACK_SIZE bytes, kmalloc'd */
    char *ustr[4];              /* the syscall's user strings, copied in (user_string); made on first use */
    int ustr_err;                        /* (why the last one failed: -EFAULT, -ENAMETOOLONG) */
    struct file **held;         /* the files this syscall looked up (fd_get): referenced until it returns */
    int nheld, held_max;
    uint64_t kstack_top;
    uint64_t ctx;               /* saved kernel rsp while switched out (swtch) */
    struct trapframe *tf;       /* the user frame at the top of the kernel stack */
    struct thread_arch arch;    /* the arch's per-thread state (FPU, TLS) */
    void *chan;                 /* what a sleeping process waits for */
    int nointr;                 /* that sleep is one signals do not end (D: SysRq's w) */
    int killable;               /* that sleep ends only for SIGKILL (sleep_killable) */
    struct proc *wnext, *wprev; /* the sleepers hashed by chan (wakeup looks at those alone) */
    uint64_t poll_keys;         /* poll, select, epoll_wait asleep: the keyed files looked at (poll_key) */
    int poll_keyed;             /* ... and only their keyed wakeups wake it (else all do) */
    int wlinked;
    /* proc.c's indexes, so that no common path scans the table (0043):
       the run queue (on it while runnable), the deadlines list (while
       wake_tick or alarm_tick is set), the pid hash; futex.c's waiters,
       by key */
    struct proc *rq_next, *rq_prev;
    int on_rq;
    struct proc *tl_next, *tl_prev;
    int on_tl;
    struct proc *pid_next;
    struct proc *fw_next, *fw_prev;
    int fw_list;                /* its futex list's index, plus one (0: on none) */
    uint64_t wake_tick;         /* timed sleep: wake at this tick (0: no timeout) */
    uint64_t wake_ns;           /* and, finer, at this clock_ns (0: at the tick): the timer is armed for it */
    uint64_t hr_tick, hr_ns;    /* this syscall's timeout (ticks_for): its tick, and the clock_ns it ends at */
    long sys_nr;                /* the syscall being run, for restarts */
    int no_restart;             /* not this time: its timeout would start over (sock_wait) */

    /* memory */
    struct mm *mm;              /* the address space, shared by threads */

    /* files */
    struct fdtable *fdt;        /* descriptors, shared by threads */
    struct ns *ns[8];           /* its namespaces, by NS_* (ns.c); 0: the first one */
    /* the places its call's path walks started from and came to: they may
       be removed or unmounted while it sleeps, but not freed */
#define WALKED 8
    struct path walked[WALKED];
    uint8_t nwalked;            /* (of them the last WALKED) */
    uint8_t walk_dead;          /* one of them was all that kept a dead one: swept as the call ends */
    uint32_t walk_resolve;      /* openat2's RESOLVE_ flags, for the path walk (fs/ramfs.c) while it opens */
    int exec_gains;             /* EXEC_*: in an exec whose image its caller may not see (yet): no ptrace, mem or core */
#define EXEC_GAINS  1           /* it gains privilege: until its ids are the new ones */
#define EXEC_UNREAD 2           /* the program or its dynamic linker may be run and not read: not dumpable after it */
    struct ns *net_use;         /* during a socket's syscall: its network namespace (net_now) */
    struct ns *timens_child;    /* the time namespace its children go in (unshare, setns); 0: its own */
    struct ns *pidns_child;     /* the pid namespace its children go in (unshare, setns); 0: its own */
    struct { uint64_t cur, max; } rlim[NRLIMIT];    /* getrlimit/setrlimit */
    int nice;                   /* -20 (favoured) .. 19 */
    uint64_t cpus_allowed;      /* the CPUs it may run on (bit i: CPU i); 0: any */
    uint64_t cpus_user;         /* what sched_setaffinity asked (0: any): cpus_allowed is it within its cpuset's */
    uint8_t freeze_kick;        /* its cgroup is being frozen: its sleep ends, it stops on its way out (cgroup.c) */
    uint8_t frozen;             /* stopped there, in cgroup_freeze_wait */
    int ioprio;                 /* ioprio_set's value, kept and reported */
    int sched_skip;             /* turns given up so far (a positive nice) */
    unsigned sched_turn;        /* turns had: nice's parts of a turn by it */
    int slice_left;             /* ticks left in this turn (a negative nice) */
    int policy;                 /* SCHED_OTHER 0, FIFO 1, RR 2, BATCH 3, IDLE 5 */
    int rt_prio;                /* 1..99 for FIFO and RR: they run first, highest first */
    void (*kfn)(void *);        /* a kernel thread's work (kthread_create); 0: a process */
    int kuser;
    int nolock;                 /* this syscall ran without the big lock (0192): user_return takes it only if needed */
    int hotplug;                /* kernel.hotplug's helper (counted: at most HP_MAX at once) */                  /* kfn makes it a process: it execs, then leaves for user mode (hotplug) */
    void *karg;
    void *rtos_tsem;            /* rtos users' per-thread semaphore (wifi_osi.c), made on first use */
    uint32_t personality;       /* personality(2)'s value, kept */
    int membarrier;             /* membarrier registrations (the leader's) */
    int nosigpipe;              /* in a send with MSG_NOSIGNAL: EPIPE without the signal (sock_sigpipe) */
    struct path cwd;
    struct path root;           /* chroot; ip 0: the namespace's root */
    /* credentials (cred.c): real, effective, saved, filesystem */
    uint32_t uid, euid, suid, fsuid;
    /* capabilities (cred.c): effective, permitted, inheritable, bounding,
       ambient; and the securebits */
    uint64_t cap_eff, cap_perm, cap_inh, cap_bset, cap_amb;
    uint32_t securebits;
    /* prctl (prctl.c) */
    int pdeathsig;              /* sent when the parent goes */
    int exit_signal;            /* what its exit sends its parent: clone's low byte, 0 none; SIGCHLD after an exec */
    int execed;                 /* it exec'ed since its fork (setpgid by its parent: EACCES) */
    int child_subreaper;        /* orphaned descendants come here, not to init */
    int no_new_privs;
    uint8_t rwf;                /* this call's RWF_APPEND / RWF_NOAPPEND (preadv2, pwritev2): file_write */           /* exec grants nothing (set-uid, capabilities) */
    int dumpable;
    int mpol;                   /* set_mempolicy's memory policy (numa.c) */
    uint64_t ss_sp, ss_size;    /* sigaltstack: the alternate stack (size 0: none) */
    uint32_t ss_flags;          /* SS_AUTODISARM, or 0 */
    uint64_t auxv_va;           /* the new image's auxiliary vector, during exec */
    uint64_t mpol_nodes;        /* and its mask as given (nodes 0..63) */
    uint64_t timerslack;
    uint64_t timerslack_def;    /* what PR_SET_TIMERSLACK 0 goes back to: the creating thread's */
    int16_t oom_score_adj;      /* /proc/<pid>/oom_score_adj (the leader's is the process's); no OOM killer reads it yet */
    int16_t oom_score_adj_min;  /* how low it may go without CAP_SYS_RESOURCE */
    int thp_disable;
    /* seccomp (seccomp.c): 0 off, 1 strict, 2 filters */
    int seccomp_mode;
    struct sfilter *seccomp;
    struct lldomain *landlock;  /* its Landlock domain (landlock.c); 0: none */
    struct keyset *keys;        /* its keyrings (keys.c, the unit KEYS); 0: none yet */
    struct cgroup *cg;          /* its cgroup (cgroup.c); 0: the root */
    struct memcg *mem_over;     /* the memory limit its last page did not fit under: the OOM killer's next (memcg.c) */
    struct memcg *mem_high;     /* a memory.high its last pages took it past: user_return's (memcg_high_wait) */
    uint32_t mem_high_pages;    /* pages it was counted past that memory.high since its last wait */
    uint8_t memstall, iostall;  /* in memory reclaim or held for memory; waiting for a disk (psi.c: counts, nested) */
    uint8_t oom_killed;         /* chosen by the OOM killer */
    struct cgroup *clone_cg;    /* clone3 CLONE_INTO_CGROUP: where its next child starts */
    uint64_t cpu_charged;       /* of its CPU time, what cpu.max and cpu.weight have counted (cgroup.c) */
    uint64_t cpu_wlook;         /* when cpu.weight last looked whether it is ahead */
    uint8_t cpu_wheld;          /* held by cpu.weight: it waits for a CPU */
    uint8_t cg_in;              /* counted in its cgroup */
    uint32_t gid, egid, sgid, fsgid;
    int ngroups;
    uint32_t *groups;           /* its supplementary groups: shared, counted (cred.c's groups_*), 0 for none */
    uint32_t umask;
    uint64_t fs_group;          /* those sharing cwd, root and umask (CLONE_FS: threads) have the same number;
                                   each keeps its copy, a change goes to all (fs_set_*) */
    struct path real_root;      /* its root while openat2's RESOLVE_IN_ROOT has another in root (root_lent) */
    uint8_t root_lent;
    struct tty *ctty;           /* the controlling terminal */

    /* signals */
    uint64_t sig_pending, sig_blocked;
    struct ksiginfo siginfo[NSIG + 1];  /* with each pending signal */
    struct rtsig *rtq;                  /* real-time signals queued behind the one pending, in order */
    int rtq_n;
    uint64_t rt_used;                   /* signals whose siginfo was handed out, the next one queued */
    uint64_t saved_mask;        /* rt_sigsuspend: the mask to restore */
    uint64_t sig_waiting;       /* rt_sigtimedwait: signals that end the wait */
    uint64_t alarm_tick;        /* ITIMER_REAL (process leader): SIGALRM at this tick */
    uint64_t alarm_interval;    /* and again every this many ticks (0: once) */
    uint64_t itv_at[2];         /* (leader) ITIMER_VIRTUAL, ITIMER_PROF: the process's
                                   user / all CPU time (ns) they fire at; 0: off */
    uint64_t itv_interval[2];
    uint64_t xcpu_next;         /* (leader) RLIMIT_CPU: the CPU second of the next SIGXCPU */
    int has_saved_mask;
    uint8_t sig_frame_failed;   /* arch_signal_frame could not write the frame: signal_deliver forces SIGSEGV */
    struct sighand *sighand;    /* signal actions, shared by threads */

    int exit_status;            /* wait(2) encoding, valid when P_ZOMBIE */
    struct proc *core_by;       /* the first thread: the thread writing the core, the others wait */
    int core_parked;            /* one that waits, its registers saved */
    uint64_t core_blocked;      /* sig_blocked as the core has it */
    int group_exit, group_status;   /* the first thread: exit_group or a fatal signal ran */
    int reap_self;              /* a zombie nobody waits for (a thread): freed at once */
    int on_cpu;                 /* switched in, its context not yet saved back (0192: CONFIG_BIGLOCK=n's
                                   scheduler without the big lock: not picked, not freed, until 0) */
    struct proc *vfork_parent;  /* CLONE_VFORK: wake it on exec or exit */
    int vfork_done;
    /* futex wait */
    struct futex_q fq1;         /* futex.c: what it waits on (fq: nfq keys) */
    struct futex_q *fq;
    int nfq;
    int futex_woken;            /* which key woke it, plus one */
    /* job control: a stop or continue the parent has not collected */
    int stop_sig;
    int job_report;             /* JOB_STOPPED, JOB_CONTINUED or 0 */

    /* for /proc */
    char cmdline[256];          /* argv, NUL-separated (truncated) */
    int cmdline_len;
    char exe[128];
    uint64_t utime, stime;      /* nanoseconds spent in user mode / in the kernel */
    uint64_t acct_since;        /* (clock_ns) when the stretch being timed began */
    uint64_t gone_utime, gone_stime;    /* (leader) its threads that have exited */
    uint64_t cutime, cstime;    /* (leader) children waited for, and theirs */
    uint64_t start_tick;
};

#include "asm/smp.h"
#define current (this_cpu->cur)         /* the process running on this CPU */
extern struct proc procs[NPROC];
extern int threads_max;
extern int last_pid;
extern unsigned long forks;
extern int pid_max;                 /* /proc/sys/kernel/pid_max: pids wrap there, to 300 */             /* /proc/sys/kernel/threads-max: NPROC, or lower */
/* the slots ever used: 0..proc_hi-1. Free slots are reused (a stack) before
   a new one is taken, so this is the most threads there have been at once:
   a scan of the table stops there (for (i = 0; i < proc_hi; i++)) */
extern int proc_hi;
void proc_runnable(struct proc *p);     /* P_RUNNABLE, and on the run queue */
/* a kernel thread: fn(arg) in the kernel, never in user mode (no memory,
   no files, no signals: kill finds none); rt_prio 1..99 runs it FIFO above
   every process, 0 as any. Made only once init runs (pid 1 is init's). */
struct proc *kthread_create(void (*fn)(void *), void *arg, const char *name, int rt_prio);
void kthread_exit(void) __attribute__((noreturn));   /* the calling kernel thread ends (its slot kept) */
void proc_deadline(struct proc *p);     /* its wake_tick or alarm_tick was set: watched */
int proc_any_runnable(uint64_t cpu_mask);   /* one runnable that may run on those CPUs */
void futex_forget(struct proc *p);      /* futex.c: off its waiters' lists */
extern volatile uint64_t ticks;   /* timer ticks since boot, HZ per second */
/* CPU cpu's time (-1: all of them, added up) in user mode, the kernel,
   idle, and stolen by a virtual machine's host, in ns */
void cpu_times(int cpu, uint64_t *user, uint64_t *sys, uint64_t *idle, uint64_t *steal);
#define HZ 100
extern int idle_deep_us;          /* proc.c: an idle CPU's spells longer than this (average): a deep C-state */

/* user memory (mm/uvm.c) */
struct vma *uvm_new(struct proc *p, uint64_t start, uint64_t end, int prot);  /* may be empty */
void uvm_merge(struct proc *p, struct vma *v);    /* joined with a neighbour like it (anonymous, private) */
int uvm_add(struct proc *p, uint64_t start, uint64_t end, int prot);
struct vma *uvm_find(struct proc *p, uint64_t va);
int uvm_grow_down(struct proc *p, uint64_t va);     /* MAP_GROWSDOWN's growth on a fault below */
uint64_t uvm_page_flags(const struct vma *v);   /* a page of its own in v: PTE_U, PTE_W, PTE_NX, as v's rights are now */
struct vma *uvm_overlap(struct proc *p, uint64_t lo, uint64_t hi);  /* the lowest region meeting [lo, hi) */
void uvm_resized(struct proc *p, struct vma *v);    /* its end changed in place (brk, mremap) */
void uvm_index(struct mm *m);                       /* the list built by hand: its tree and count */
const char *vma_audit(struct mm *m, struct vma **bad, int settled);  /* 0, or what is wrong with m's regions */
extern int vma_check;                               /* vma.check=1: list and tree checked at each change */
uint64_t uvm_unmapped(struct proc *p, uint64_t len, uint64_t hint);    /* 0: no room */
uint64_t uvm_unmapped_in(struct proc *p, uint64_t len, uint64_t hint, uint64_t floor, uint64_t top);
/* bytes of [lo, hi) in regions (data: only private writable ones) */
uint64_t uvm_mapped(struct proc *p, uint64_t lo, uint64_t hi, int data);
/* RLIMIT_AS, and RLIMIT_DATA for private writable memory (data): may the
   address space grow by n bytes (Linux's may_expand_vm; ticket 0066) */
int uvm_may_grow(struct proc *p, uint64_t n, int data);
/* vm.mmap_min_addr: nothing is mapped below it (MAP_FIXED, mremap, shmat,
   ELF segments) but by CAP_SYS_RAWIO, so a kernel null dereference faults
   instead of reading what a program put there (ticket 0030) */
#define MMAP_MIN_ADDR 0x10000
int uvm_low_ok(uint64_t addr);          /* 1: addr may be mapped (EPERM else) */
int uvm_fault(struct proc *p, uint64_t va, int write);   /* 0; -1: not allowed; -ENOMEM: no memory */
int oom_kill(void);                     /* mm/oom.c: a process killed to make room (1), or nobody to (0) */
int oom_victim(int tgid);               /* that process one being killed */
struct cgroup;
struct proc *oom_choose(struct cgroup *in, uint64_t total);     /* whom to kill (in a cgroup, 0: of all) */
void oom_kill_process(struct proc *leader);
int uvm_fault_wait(struct proc *p, uint64_t va, int write);  /* uvm_fault, making room as the trap does */
long uvm_access(struct proc *t, struct mm *m, uint64_t va, void *buf, uint64_t n, int write, int force);
void proc_wake_sleeper(struct proc *p);         /* woken if asleep (the look under sched_lock: 0192) */
struct mm *mm_hold(struct proc *p);     /* p's memory, referenced (0: none); for uvm_access */
void mm_drop(struct mm *m);
int uvm_range_ok(struct proc *p, uint64_t va, uint64_t n);
long uvm_strncpy(struct proc *p, char *dst, unsigned long va, uint64_t max);   /* a user string copied once: its length, or -1 */
uint64_t user_string(uint64_t va, uint64_t max, int slot);  /* the same into the thread's slot 0-3: the copy, or 0 */
int uvm_remove(struct proc *p, uint64_t lo, uint64_t hi);
void uvm_free_all(struct proc *p);
void uvm_free_list(struct vma *v);
void uvm_writeback(struct mm *m, uint64_t lo, uint64_t hi);
int uvm_copy(struct proc *dst, struct proc *src);   /* fork: regions and pages */
int uvm_protect(struct proc *p, uint64_t lo, uint64_t hi, int prot);   /* -1: a hole, -3: more than a region may have */
int uvm_mapped_writable(struct inode *ip);  /* could any process's shared mapping write ip? */
int uvm_split(struct proc *p, uint64_t lo, uint64_t hi);   /* whole regions; -1: no memory */
int uvm_sealed(struct proc *p, uint64_t lo, uint64_t hi);
struct vma *vma_clone(struct vma *v);   /* its description (the file held again), not its pages */
int uvm_protect_pages(struct proc *p, uint64_t lo, uint64_t hi, int prot);   /* -2: no memory */
long uvm_map_device(struct proc *p, uint64_t len, int prot, uint64_t pa, int wc, struct file *hold);   /* a shared region on device memory (wc: write-combining, else uncached); its address, or -errno */
/* pages and address spaces: the rest of the kernel asks through these,
   never the page tables themselves (an MMU-less build has none) */
void uvm_init(void);                    /* after the frame allocator */
int uvm_space_new(struct mm *m);        /* m's address space, kernel part only; -ENOMEM */
void ustack_check(struct proc *p);       /* no MMU: its stack overrun is SIGSEGV (else nothing) */
#define USTACK_GUARD        0x57AC6A4Du /* (mm->stack_guard's words) */
#define USTACK_GUARD_WORDS  16
void uvm_space_free(struct mm *m);      /* its user pages and tables */
void uvm_switch(struct mm *m);          /* run on m's address space (0: the kernel's) */
void uvm_leave(void);                   /* off any process's address space (it may be freed) */
uint64_t uvm_lookup(struct proc *p, uint64_t va);   /* the frame in memory at va, or 0 */
uint64_t uvm_resident(struct proc *p, uint64_t lo, uint64_t hi);   /* pages in memory there */
uint64_t uvm_next(struct proc *p, uint64_t va, uint64_t end);      /* the first mapped page there, or end */
void uvm_discard(struct proc *p, uint64_t lo, uint64_t hi);   /* free those pages; the regions stay */
struct inode;
void uvm_file_shrunk(struct inode *ip, uint64_t size);  /* a file cut short: its mapped pages past the end go */
int uvm_install(struct proc *p, uint64_t va, uint64_t pa, int write);   /* frame pa at page va (the old one freed) */
int uvm_move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len);   /* mremap's: the pages in memory move */
/* where a new mapping of len bytes goes: at addr if fixed (1: MAP_FIXED,
   whatever is there goes; 2: MAP_FIXED_NOREPLACE), else where there is
   room (addr a hint); its address or -errno. Without an MMU the memory is
   taken here: the address is the memory's */
long uvm_place(struct proc *p, uint64_t addr, uint64_t len, int fixed);
long uvm_place_like(struct proc *p, uint64_t addr, uint64_t len, uint64_t like);   /* where there is room, of the colour of like (mm.h) */
int uvm_populate(struct proc *p, struct vma *v);       /* a new file mapping's pages, if needed now */
int uvm_grow(struct proc *p, uint64_t from, uint64_t to);  /* may a region grow over [from, to)? 0 or -ENOMEM */
long sys_madvise(uint64_t start, uint64_t len, int advice);
long sys_process_madvise(int pidfd, unsigned long uiov, uint64_t n, int advice, unsigned flags);
long sys_process_mrelease(int pidfd, unsigned flags);
long sys_mseal(uint64_t start, uint64_t len, uint64_t flags);
long arch_cpuinfo(char *buf, size_t n);  /* /proc/cpuinfo */
long arch_interrupts(char *buf, size_t n);       /* /proc/interrupts */
uint64_t irq_total(void);               /* interrupts so far, all CPUs (/proc/stat) */
uint64_t arch_hwcap(void);               /* AT_HWCAP */
long sys_sigaltstack(unsigned long uss, unsigned long uoss);
uint64_t signal_frame_size(void);        /* AT_MINSIGSTKSZ */
void elf_auxv_creds(struct proc *p, int secure);   /* after cred_exec */
long sys_set_mempolicy(int mode, uint64_t umask, uint64_t maxnode);
long sys_get_mempolicy(unsigned long upolicy, uint64_t umask, uint64_t maxnode, uint64_t addr,
                       uint64_t flags);
long sys_mbind(uint64_t start, uint64_t len, int mode, uint64_t umask, uint64_t maxnode,
               unsigned flags);
long sys_migrate_pages(int pid, uint64_t maxnode, uint64_t uold, uint64_t unew);
long sys_move_pages(int pid, uint64_t count, unsigned long upages, unsigned long unodes, unsigned long ustatus,
                    int flags);
long sys_set_mempolicy_home_node(uint64_t start, uint64_t len, uint64_t home, uint64_t flags);
struct mm *mm_new(void);
long futex_wake(struct proc *p, uint64_t uaddr, int n);    /* futex.c */
long futex_wake_nolock(uint64_t uaddr, int op, uint32_t val, uint32_t val3);    /* (no big lock: 0192) */
long futex_wait_nolock(uint64_t uaddr, int op, uint32_t val, uint32_t val3);    /* (no big lock, no timeout: 0192 step 3) */
long sys_futex(uint64_t uaddr, int op, uint32_t val, unsigned long a3, uint64_t uaddr2, uint32_t val3);
long sys_futex_waitv(unsigned long uw, unsigned n, unsigned flags, uint64_t uts, int clock);
long sys_futex2_wake(uint64_t uaddr, uint64_t mask, int n, unsigned flags);
long sys_futex2_wait(uint64_t uaddr, uint64_t val, uint64_t mask, unsigned flags, uint64_t uts,
                     int clock);
long sys_futex2_requeue(unsigned long uw, unsigned flags, int n, int n2);
/* syscall.c: a clock's time; the tick a relative time from now comes at */
int clock_read(int clock, int64_t *sec, int64_t *nsec);          /* as current's time namespace shows it */
int clock_read_host(int clock, int64_t *sec, int64_t *nsec);     /* the host's */
/* nanoseconds from (s, ns) to (sec, nsec), held to +-4e18 (about 126
   years): a time at INT64_MAX seconds (systemd's CANCEL_ON_SET timerfd)
   overflowed the product and came out past, due at once */
static inline int64_t ns_until(int64_t sec, int64_t nsec, int64_t s, int64_t ns)
{
    int64_t ds;
    if (__builtin_sub_overflow(sec, s, &ds) || ds > 4000000000LL)
        ds = sec > s ? 4000000000LL : -4000000000LL;
    else if (ds < -4000000000LL)
        ds = -4000000000LL;
    return ds * 1000000000 + (nsec - ns);
}
uint64_t ticks_after(int64_t sec, int64_t nsec);
struct proc *proc_leader(struct proc *p);       /* the first thread of p's process */
int signal_send_process(struct proc *p, int sig);   /* to some thread of p's process */

/* Load the ELF64 executable ip (and its interpreter, if it names one) into
   p's (empty) address space and build the initial stack. Fills in the entry point and the stack pointer. */
int find_exec(struct path cwd, const char *path, struct inode **ip, struct mount **m);  /* a file the caller may run */
int elf_exec(struct proc *p, struct inode *ip, const char *execfn, char *const argv[],
             char *const envp[], uint64_t *entry, uint64_t *user_rsp);

/* processes (proc.c) */
void proc_start_init(const char *path, char *const argv[], const char *cwd);
void scheduler(void) __attribute__((noreturn));
void sched(void);                       /* give up the CPU (state already set) */
int idle_poll(void);                    /* an idle CPU awake a while before it halts: 1 if work came (the arch's; weak: 0) */
void yield(void);
/* in a system call that may run long (gigabytes generated or copied): the
   CPU given up if its time is up; 2 if SIGKILL is pending, 1 another
   signal, else 0 (stop there, with what was done: Linux's cond_resched and
   signal checks in such loops; with the one lock, every other process
   waited; 0055). Regular files stop only for 2, as Linux's. */
int syscall_break(void);
int sleep_on(void *chan);
int sleep_until_flag(void *chan, uint64_t tick, volatile int *flag);
void proc_runnable_locked(struct proc *p);       /* (sched_lock held: spin.h) */               /* -EINTR when a signal is pending */
void sleep_nointr(void *chan);                 /* until a wakeup (or any signal); loop */
void sleep_nointr_until(void *chan, uint64_t tick);     /* the same, or until that tick */
int sleep_until(void *chan, uint64_t tick);
/* until a wakeup; of signals only SIGKILL ends it (-EINTR): Linux's
   TASK_KILLABLE, for work that must not be given up and asked again */
int sleep_killable(void *chan);
int sleep_killable_ns(void *chan, uint64_t until);      /* the same, or until clock_ns says so */
void wakeup(void *chan);
void wakeup_one(void *chan);            /* one sleeper (the longest asleep): each takes one piece of work */
/* Keyed wakeups of pollers (ticket 0082). Every poller sleeps on poll_chan
   and wakeup(&poll_chan) wakes them all. A file whose changes are many
   (an eventfd: a device's interrupts) instead names itself: its poll calls
   poll_key(obj), adding obj's bit to the poller's set; its changes call
   poll_wake_key(obj), which wakes the sleepers on poll_chan that looked at
   obj (by the bit: perhaps a few more) and every sleeper there that is
   not a poller (a blocking read, say). poll_sleep: a poller's sleep, its
   set kept for poll_wake, then emptied for the next look. A file that
   cannot say what it depends on (epoll in poll) calls poll_key_all. */
void poll_key(const void *obj);
void poll_key_all(void);
void poll_wake_key(const void *obj);
int poll_sleep(uint64_t deadline);
void timer_tick(int from_user);
/* fine timeouts: a timed sleep whose tick came from this syscall's
   ticks_for ends at its clock_ns, not at the tick (HZ is 100: a 10 us
   sleep took 20 ms); the timer is armed for the earliest (0087) */
int deadline_passed(uint64_t tick);     /* tick reached, or (its own) fine time */
uint64_t hr_next(void);                 /* the earliest fine deadline (~0: none) */
void arch_timer_soon(uint64_t ns);      /* arch: this CPU's timer fires by ns (weak: nothing) */
void arch_timer_rearm(void);            /* arch: after a timer interrupt, armed for the next tick or hr_next */
int defer_register(void (*fn)(void));   /* deferred work, run by the scheduler under the big lock; its bit */
void defer_raise(int bit);              /* soon (from an interrupt too) */
void ticks_catch_up(void);              /* ticks up to the clock, and what falls due */
long ptimer_create(int clock, const uint8_t *sev, int *idp);    /* ptimer.c */
long ptimer_settime(int id, int flags, const int64_t *its, int64_t *old);
long ptimer_gettime(int id, int64_t *its);
long ptimer_getoverrun(int id);
void ptimer_taken(int tgid, int id, int32_t overrun);
long ptimer_delete(int id);
void ptimer_drop(int tgid);
void ptimer_tick(void);
/* ptrace.c */
#define PT_SEIZED    1
#define PT_SYSCALL   2
#define PT_STEP      4
#define PT_INTERRUPT 8
#define PT_LISTEN    16
#define PT_TRAPPING  32          /* attached in a group stop: into a ptrace-stop when it wakes */
#define PTS_SIGNAL         1
#define PTS_GROUP          2
#define PTS_SYSCALL_ENTRY  3
#define PTS_SYSCALL_EXIT   4
#define PTS_EVENT          5
struct trapframe;
long sys_process_vm(int pid, unsigned long liov, uint64_t lcnt, unsigned long riov, uint64_t rcnt,
                    uint64_t flags, int write);
int ptrace_may_access(struct proc *q);         /* (procvm.c) */
int ptrace_may_attach(struct proc *q);
int ptrace_may_access_fs(struct proc *q);       /* /proc's: by the caller's fsuid, fsgid */
#ifdef CONFIG_PTRACE
long sys_ptrace(long req, int pid, unsigned long addr, unsigned long data);
void ptrace_notify(struct proc *p, int code, int status);
int ptrace_stop(int kind, int status);
int ptrace_event(int event, uint64_t msg);
int ptrace_signal(int sig);
void ptrace_group_stop(int sig);
int ptrace_syscall_enter(struct trapframe *tf);
void ptrace_syscall_exit(struct trapframe *tf);
void ptrace_user_return(struct trapframe *tf);
int ptrace_fork(struct proc *p, struct proc *c, uint64_t flags);
void ptrace_exit(struct proc *p, int wstatus);
void ptrace_exec(int old_tid);
#else
/* no ptrace: nothing is ever traced, so these are never reached with a
   tracer; ptrace(2) is not there */
static inline long sys_ptrace(long req, int pid, unsigned long addr, unsigned long data)
{
    (void)req; (void)pid; (void)addr; (void)data;
    return -38;                         /* ENOSYS */
}
static inline void ptrace_notify(struct proc *p, int code, int status) { (void)p; (void)code; (void)status; }
static inline int ptrace_stop(int kind, int status) { (void)kind; (void)status; return 0; }
static inline int ptrace_event(int event, uint64_t msg) { (void)event; (void)msg; return 0; }
static inline int ptrace_signal(int sig) { return sig; }
static inline void ptrace_group_stop(int sig) { (void)sig; }
static inline int ptrace_syscall_enter(struct trapframe *tf) { (void)tf; return 0; }
static inline void ptrace_syscall_exit(struct trapframe *tf) { (void)tf; }
static inline void ptrace_user_return(struct trapframe *tf) { (void)tf; }
static inline int ptrace_fork(struct proc *p, struct proc *c, uint64_t flags) { (void)p; (void)c; (void)flags; return 0; }
static inline void ptrace_exit(struct proc *p, int wstatus) { (void)p; (void)wstatus; }
static inline void ptrace_exec(int old_tid) { (void)old_tid; }
#endif
/* seccomp.c */
struct sfilter;
#ifdef CONFIG_SECCOMP
void seccomp_fork(struct proc *c, struct proc *p);
void seccomp_release(struct proc *p);
int seccomp_count(struct proc *p);
int seccomp_enter(struct trapframe *tf);
long sys_seccomp(unsigned op, unsigned flags, unsigned long uargs);
long seccomp_prctl(uint64_t mode, uint64_t prog);
struct file;
int seccomp_listener_poll(struct file *f);
void seccomp_listener_close(struct file *f);
long seccomp_listener_ioctl(struct file *f, uint64_t req, unsigned long arg);
#else   /* as Linux without CONFIG_SECCOMP: the calls answer EINVAL */
static inline void seccomp_fork(struct proc *c, struct proc *p) { (void)c; (void)p; }
static inline void seccomp_release(struct proc *p) { (void)p; }
static inline int seccomp_count(struct proc *p) { (void)p; return 0; }
static inline int seccomp_enter(struct trapframe *tf) { (void)tf; return 0; }
static inline long sys_seccomp(unsigned op, unsigned flags, uint64_t uargs) { (void)op; (void)flags; (void)uargs; return -22; }   /* EINVAL */
static inline long seccomp_prctl(uint64_t mode, uint64_t prog) { (void)mode; (void)prog; return -22; }   /* EINVAL */
struct file;
static inline int seccomp_listener_poll(struct file *f) { (void)f; return 0; }
static inline void seccomp_listener_close(struct file *f) { (void)f; }
static inline long seccomp_listener_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
#endif
/* mqueue.c */
struct file;
struct inode;
void mqueue_init(void);
struct inode *mqueue_root(void);
long sys_mq_open(uint64_t uname, int oflag, uint32_t mode, unsigned long uattr);
long sys_mq_unlink(uint64_t uname);
long sys_mq_timedsend(int fd, unsigned long ubuf, uint64_t len, uint32_t prio, uint64_t uts);
long sys_mq_timedreceive(int fd, unsigned long ubuf, uint64_t len, unsigned long uprio, uint64_t uts);
long sys_mq_notify(int fd, unsigned long usev);
long sys_mq_getsetattr(int fd, unsigned long unew, unsigned long uold);
int mqueue_poll(struct file *f);
long mqueue_read(struct file *f, void *buf, uint64_t n);
void mqueue_close(struct file *f);
long mqueue_name(struct file *f, char *buf, size_t n);
int *mqueue_limit(int which);                /* /proc/sys/fs/mqueue: msg_max, msgsize_max, queues_max, msg_default, msgsize_default */
int mqueue_limit_ok(int which, int v);
/* syscall.c: the tick an absolute CLOCK_REALTIME time comes at (now, if past) */
uint64_t realtime_deadline(int64_t sec, int64_t nsec);
/* timex.c, and the realtime clock it disciplines (syscall.c) */
void timex_tick(void);
long sys_adjtimex(unsigned long ut, int old);   /* old: struct timex of 32-bit longs */
long sys_clock_adjtime(int clock, uint64_t ut, int old);
void realtime_shift(int64_t ns);
void realtime_now(int64_t *sec, int64_t *nsec);
/* prctl.c */
long sys_prctl(int option, unsigned long a2, uint64_t a3, uint64_t a4, uint64_t a5);
/* ipc.c: System V IPC; pointers are kernel-checked by the callers */
long sys_shmget(int32_t key, uint64_t size, int flag);
long sys_shmat(int id, uint64_t addr, int flag);
long sys_shmdt(uint64_t addr);
long sys_shmctl(int id, int cmd, void *buf);
long sys_semget(int32_t key, int nsems, int flag);
struct sembuf_k;
long sys_semtimedop(int id, const struct sembuf_k *ops, int nops, const int64_t *timeout);
long semctl_argsize(int id, int cmd);
long sys_semctl(int id, int num, int cmd, unsigned long arg);
long sys_msgget(int32_t key, int flag);
long sys_msgsnd(int id, const void *msgp, uint64_t size, int flag);
long sys_msgrcv(int id, void *msgp, uint64_t size, int64_t type, int flag);
long sys_msgctl(int id, int cmd, void *buf);
void ipc_exit(int tgid);
/* syscall.c: a new region, as mmap places it (ip: a shared file mapping) */
long map_region(uint64_t addr, uint64_t len, int prot, int flags, struct inode *ip, uint64_t off);
int cpu_clock_of(int clock, struct proc **who, int *thread);   /* 1, 0 (not one), -EINVAL */
uint64_t cpu_clock_ns(struct proc *who, int thread);
struct proc *proc_find(int pid);
struct proc *proc_find_user(int vpid);          /* as the caller's pid namespace numbers it */
#define HELPER_ARGS 32
int user_helper(char *const argv[], struct file *in, int pidfd);    /* a program run by the kernel, in its standard input
                                           (then its own), a pidfd for process pidfd its descriptor 3; 0 or an error */
void hotplug_event(const char *ev, size_t len);     /* a kernel uevent: kernel.hotplug's helper run for it */
extern char hotplug_path[256];          /* /proc/sys/kernel/hotplug: "" none */
void proc_exit(int status) __attribute__((noreturn));     /* exit(status): this thread */
void proc_exit_group(int status) __attribute__((noreturn));
void proc_kill_self(int sig) __attribute__((noreturn));  /* killed by sig */
void proc_kill_thread(int sig) __attribute__((noreturn)); /* this thread alone, killed by sig */
long proc_fork(uint64_t flags, uint64_t child_stack, unsigned long ptid, unsigned long ctid, uint64_t tls,
               unsigned long pidfd);         /* pidfd: where CLONE_PIDFD's goes */
long proc_execve(const char *path, char *const argv[], char *const envp[]);
/* execveat: path (a kernel string) from dir, or the inode ip itself */
long proc_execveat(struct path dir, struct inode *ip, const char *path, char *const argv[],
                   char *const envp[]);
long proc_unshare(uint64_t flags);
int procs_at(struct mount *m, struct inode *ip);    /* is one in mount m, or (m 0) in the directory ip? */
void fs_set_cwd(struct path p);         /* the working directory, root, umask of current and those it shares them with */
void fs_set_root(struct path p);
void fs_set_umask(uint32_t m);
int fs_is_shared(struct proc *p);       /* another process or thread shares them */
long proc_wait4(int pid, unsigned long status_va, int options, unsigned long rusage_va);
long proc_waitid(int idtype, int id, unsigned long info_va, int options, unsigned long rusage_va);
void proc_times(struct proc *l, uint64_t *utime, uint64_t *stime);  /* a process's ns */
uint64_t stolen_most(void);              /* ns the host took of the CPU it took most of */
void thread_times(struct proc *q, uint64_t *utime, uint64_t *stime);
extern int randomize_va_space;          /* elf.c: ASLR, as the sysctl says */
void acct_enter(struct proc *p);        /* into the kernel from user mode */
void acct_kernel(struct proc *p);       /* charge its kernel time until now */
void itimer_cpu_get(struct proc *l, int which, uint64_t *value, uint64_t *interval);
void itimer_cpu_set(struct proc *l, int which, uint64_t value, uint64_t interval);
void rusage_fill(void *ru, uint64_t utime, uint64_t stime);

/* signals (signal.c) */
int signal_send(struct proc *p, int sig);         /* from the kernel: SI_KERNEL */
int signal_send_info(struct proc *p, int sig, const struct ksiginfo *info);
int signal_send_process_info(struct proc *p, int sig, const struct ksiginfo *info);
void siginfo_user(struct ksiginfo *k, int code);   /* code, and the caller's pid and uid */
long sigset_in(uint64_t *m, unsigned long va, uint64_t size);   /* a program's signal set: 0, -EINVAL (its size), -EFAULT */
long sigset_out(uint64_t m, unsigned long va);
void siginfo_out(int sig, const struct ksiginfo *k, void *out);  /* a 128-byte siginfo_t */
int signal_take(struct proc *p, uint64_t set, struct ksiginfo *info);  /* the lowest; 0: none */
void signal_drop_queued(struct proc *p, uint64_t set);    /* queued real-time ones of set: gone */
int signal_send_group(int pgid, int sig);
struct ksiginfo;
long signal_kill_group(int pgid, int sig, const struct ksiginfo *info); /* a user's: each member checked */
int signal_pending(struct proc *p);
int signal_wanted(struct proc *p, int sig);   /* not ignored, not blocked */     /* an unblocked signal waits */
void signal_deliver(struct trapframe *tf);   /* on the way back to user mode */
long sys_rt_sigaction(int sig, unsigned long act, unsigned long oact, uint64_t size);
long sys_rt_sigprocmask(int how, unsigned long set, unsigned long oset, uint64_t size);
long sys_rt_sigreturn(struct trapframe *tf);        /* (the arch's signal.c) */
/* what a signal frame's uc_stack shows: the alternate stack before the
   signal (SS_AUTODISARM may take it away) */
struct sig_stack {
    uint64_t sp, size;
    int32_t flags;
};
/* the arch's signal.c: the frame for a handler on the user stack below sp
   (16-aligned or less), the frame pointed at the handler; mask: what
   sigreturn restores */
void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t mask);
long signal_set_altstack(struct proc *p, uint64_t ss_sp, uint64_t size, uint32_t flags, uint64_t sp);
void stack_out(uint8_t *b, uint64_t sp, int32_t flags, uint64_t size);   /* a stack_t, the program's layout */
void signal_set_blocked(struct proc *p, uint64_t mask);     /* (never SIGKILL, SIGSTOP) */
long sys_kill(int pid, int sig);
int signal_init_drops(struct proc *t, int sig);  /* an init's: drop sig */

/* Called with the exit status when init is gone. */
void kernel_shutdown(int status) __attribute__((noreturn));
void kernel_restart(void) __attribute__((noreturn));

#endif
