/* Rainyday: processes and the scheduler.
 *
 * Every CPU runs a scheduler loop; the big kernel lock (smp.c) lets one CPU
 * at a time into the kernel. The kernel runs with interrupts off; they are
 * on in user mode and while the scheduler waits for work. A process gives up the CPU in sched():
 * it switches (swtch) to the scheduler's stack, and the scheduler switches to
 * the next runnable process. The timer preempts a process running in user
 * mode (user_return calls yield).
 */
#include "cgroup.h"
#include "memcg.h"
#include "psi.h"
#include "proc.h"
#include "coredump.h"
#include "vdso.h"
#include "landlock.h"
#include "keys.h"
#include "invariants.h"
#include "asm/clock.h"
#include "cred.h"
#include "mm.h"
#include "kprof.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
extern const char *trace_name;     /* syscall.c */
#include "panic.h"
#include "lib/string.h"
#include "tty.h"
#include "net/net.h"
#include "asm/trap.h"
#include "asm/layout.h"
#include "uabi.h"
#include "uaccess.h"
#include "asm/atomic.h"
#include "asm/cpu.h"
#include "ns.h"
#include "rulsw.h"
#include "spin.h"

static void idle_stolen(void);

struct proc procs[NPROC];
volatile uint64_t ticks;
int idle_deep_us = 200;               /* (/proc/sys/kernel/idle_deep_us) */
static struct proc *initproc;
static int next_pid = 1;
/* a kernel stack, with the arch's thread state (the FPU's) below it */
#define KBLOCK (KSTACK_SIZE + arch_thread_extra())

static void set_name(struct proc *p, const char *path)
{
    const char *base = path;
    for (const char *s = path; *s; s++)
        if (*s == '/' && s[1])
            base = s + 1;
    size_t i = 0;
    for (; base[i] && base[i] != '/' && i < sizeof p->name - 1; i++)
        p->name[i] = base[i];
    p->name[i] = 0;
}

/* the stack's lowest word: above the arch's area at the block's start */
static uint64_t *kstack_end(struct proc *p)
{
    return (uint64_t *)(unsigned long)(((uint64_t)(unsigned long)p->kstack + arch_thread_extra() + 7) & ~7ULL);
}

void kstack_check(struct proc *p)
{
    if (p->kstack && *kstack_end(p) != KSTACK_MAGIC) {
        kprintf("rainyday: pid %d (%s): its kernel stack overflowed\n", p->pid, p->name);
        panic("kernel stack overflow");
    }
}

/* ---- the table's indexes (0043) ----
   Nothing that runs on every switch, wakeup, tick or fork scans the
   table: free slots are a stack, pids a hash, runnable threads a queue
   (in the order they became runnable: the pick takes the first that
   fits, and a thread that yields goes to the end), and the threads with
   a deadline (a timed sleep, an alarm) a list, looked at only on a tick
   when the earliest is due. All under the kernel lock, as the table. */

int proc_hi;                            /* slots 0..proc_hi-1 have been used: scans stop there */
static int free_top = -1;               /* the free slots: free_slots[0..free_top] */
static int free_slots[NPROC];

#define PID_HASH 1024
static struct proc *pid_hash[PID_HASH];

static void pid_hash_remove(struct proc *p)
{
    struct proc **pp = &pid_hash[(unsigned)p->pid % PID_HASH];
    while (*pp && *pp != p)
        pp = &(*pp)->pid_next;
    if (*pp)
        *pp = p->pid_next;
    p->pid_next = 0;
}

static struct proc *rq_head, *rq_tail;
static uint64_t fs_groups;              /* the last fs_group given out */

/* (CONFIG_BIGLOCK=n) the run queue, the sleepers' lists and the moves
   between sleeping and runnable: what a wake without the big lock
   touches (spin.h) */
struct spin sched_lock;

static void rq_remove(struct proc *p)
{
    if (!p->on_rq)
        return;
    if (p->rq_prev)
        p->rq_prev->rq_next = p->rq_next;
    else
        rq_head = p->rq_next;
    if (p->rq_next)
        p->rq_next->rq_prev = p->rq_prev;
    else
        rq_tail = p->rq_prev;
    p->rq_next = p->rq_prev = 0;
    p->on_rq = 0;
}

/* p may run: queued at the end (unless it still is, from before: a
   thread leaving the queue's states is dropped from it lazily, by the
   pick) */
void proc_runnable(struct proc *p)
{
    spin_lock(&sched_lock);
    proc_runnable_locked(p);
    spin_unlock(&sched_lock);
}

/* p woken if it sleeps: the look and the wake under sched_lock, so that a
   sleeper without the big lock (0192: a futex wait) either sees what the
   caller set before (a pending signal) or is seen asleep and woken */
void proc_wake_sleeper(struct proc *p)
{
    spin_lock(&sched_lock);
    if (p->state == P_SLEEPING)
        proc_runnable_locked(p);
    spin_unlock(&sched_lock);
}

void proc_runnable_locked(struct proc *p)
{
    p->state = P_RUNNABLE;
    if (p->on_rq)
        return;
    p->rq_next = 0;
    p->rq_prev = rq_tail;
    if (rq_tail)
        rq_tail->rq_next = p;
    else
        rq_head = p;
    rq_tail = p;
    p->on_rq = 1;
}

int proc_any_runnable(uint64_t mask)
{
    int any = 0;
    spin_lock(&sched_lock);
    for (struct proc *q = rq_head; q && !any; q = q->rq_next)
        if (q->state == P_RUNNABLE && !q->on_cpu && (!q->cpus_allowed || (q->cpus_allowed & mask)))
            any = 1;                    /* (one still switching away: its own CPU looks again) */
    spin_unlock(&sched_lock);
    return any;
}

static struct proc *tl_head;
static uint64_t next_due = ~0ULL;       /* the earliest deadline on the list (or later) */
static uint64_t next_ns = ~0ULL;        /* the earliest fine one (wake_ns) on it (or later) */

uint64_t hr_next(void)
{
    return next_ns;
}

__attribute__((weak)) void arch_timer_soon(uint64_t ns) { (void)ns; }
__attribute__((weak)) void arch_timer_rearm(void) {}

int deadline_passed(uint64_t tick)
{
    if (!tick)
        return 0;
    if (ticks >= tick)
        return 1;
    struct proc *p = current;
    return p && p->hr_tick == tick && clock_ns() >= p->hr_ns;
}

/* the sleepers whose fine time has come woken: on each timer interrupt
   (armed for the earliest) and each look at the ticks */
static void hr_expire(void)
{
    if (next_ns == ~0ULL)
        return;
    uint64_t now = clock_ns();
    if (now < next_ns)
        return;
    next_ns = ~0ULL;
    for (struct proc *p = tl_head; p; p = p->tl_next) {
        if (!p->wake_ns)
            continue;
        if (p->state == P_SLEEPING && now >= p->wake_ns) {
            proc_wake_sleeper(p);       /* (looked at again under sched_lock: with n a lock-free waker may have woken it, and it runs) */
            this_cpu->need_resched = 1; /* (it runs now, not after what runs here used up its slice: K2) */
        }
        else if (p->state == P_SLEEPING && p->wake_ns < next_ns)
            next_ns = p->wake_ns;
    }
}

static uint64_t due_of(struct proc *p)
{
    uint64_t d = p->wake_tick;
    if (p->alarm_tick && (!d || p->alarm_tick < d))
        d = p->alarm_tick;
    return d;
}

static void tl_remove(struct proc *p)
{
    if (!p->on_tl)
        return;
    if (p->tl_prev)
        p->tl_prev->tl_next = p->tl_next;
    else
        tl_head = p->tl_next;
    if (p->tl_next)
        p->tl_next->tl_prev = p->tl_prev;
    p->tl_next = p->tl_prev = 0;
    p->on_tl = 0;
}

void proc_deadline(struct proc *p)
{
    uint64_t d = due_of(p);
    if (!d)
        return;                         /* (cleared: dropped by the next look) */
    if (d < next_due)
        next_due = d;
    if (p->wake_ns && p->wake_ns < next_ns) {
        next_ns = p->wake_ns;
        arch_timer_soon(next_ns);
    }
    if (p->on_tl)
        return;
    p->tl_prev = 0;
    p->tl_next = tl_head;
    if (tl_head)
        tl_head->tl_prev = p;
    tl_head = p;
    p->on_tl = 1;
}

int threads_max = NPROC;
unsigned long forks;                    /* processes and threads made since boot (/proc/stat's "processes") */
int last_pid;                           /* the pid given last (/proc/loadavg's last field, as Linux's) */
int pid_max = 32768;                    /* (Linux's default for a few CPUs; systemd raises it) */

/* the next pid: counting up to pid_max, then from 300 again (Linux's
   RESERVED_PIDS), past any still in use as a process's, thread group's,
   process group's or session's id */
static int pid_next(void)
{
    static int wrapped;
    for (int tries = 0; tries <= pid_max; tries++) {
        if (next_pid >= pid_max) {
            next_pid = pid_max > 300 ? 300 : 2;
            wrapped = 1;
        }
        int c = next_pid++;
        if (!wrapped)
            return c;
        int taken = 0;
        for (int i = 0; i < proc_hi && !taken; i++) {
            struct proc *q = &procs[i];
            taken = q->state != P_UNUSED && (q->pid == c || q->tgid == c || q->pgid == c || q->sid == c);
        }
        if (!taken)
            return c;
    }
    return next_pid++;                  /* (none free: not reached, the table is far smaller) */
}

static struct proc *proc_alloc(void)
{
    struct proc *p = 0;
    static int filled;
    if (!filled++)
        for (int i = NPROC - 1; i >= 0; i--)
            free_slots[++free_top] = i;     /* (once, at the first: slot 0 given first) */
    if (free_top >= 0) {
        p = &procs[free_slots[free_top--]];
        if (p - procs >= proc_hi)
            proc_hi = (int)(p - procs) + 1;
    }
    if (!p) {
        static int told;                /* (once: a fork bomb would fill the log) */
        if (!told++)
            kprintf("rainyday: process table full (%d slots, threads included): fork and clone fail with EAGAIN\n", NPROC);
        return 0;
    }
    memset(p, 0, sizeof *p);
    p->kstack = kmalloc(KBLOCK);
    if (!p->kstack) {
        free_slots[++free_top] = (int)(p - procs);
        return 0;
    }
    arch_thread_init(p, p->kstack);
    *kstack_end(p) = KSTACK_MAGIC;
    p->kstack_top = ((uint64_t)(unsigned long)p->kstack + KBLOCK) & ~15UL;
    p->tf = (struct trapframe *)(unsigned long)(p->kstack_top - sizeof(struct trapframe));
    /* the first switch to p "returns" into fork_trampoline, which leaves
       the kernel through p->tf */
    p->ctx = arch_initial_ctx(p->tf);
    p->pid = last_pid = pid_next();
    forks++;
    p->pid_next = pid_hash[(unsigned)p->pid % PID_HASH];
    pid_hash[(unsigned)p->pid % PID_HASH] = p;
    p->umask = 022;
    p->fs_group = ++fs_groups;
    /* Linux's defaults: what fork does not copy over, init starts with */
    for (int r = 0; r < NRLIMIT; r++)
        p->rlim[r].cur = p->rlim[r].max = ~0ULL;     /* RLIM_INFINITY */
    p->rlim[3].cur = 8 << 20;                       /* RLIMIT_STACK: 8 MiB */
    p->rlim[4].cur = 0;                             /* RLIMIT_CORE */
    p->rlim[7].cur = 1024;                          /* RLIMIT_NOFILE */
    p->rlim[7].max = NFILE_HARD;
    p->rlim[8].cur = p->rlim[8].max = 8 << 20;      /* RLIMIT_MEMLOCK */
    p->rlim[12].cur = p->rlim[12].max = 819200;     /* RLIMIT_MSGQUEUE */
    p->rlim[13].cur = p->rlim[13].max = 0;          /* RLIMIT_NICE: raised by a user only (as Linux) */
    p->rlim[14].cur = p->rlim[14].max = 0;          /* RLIMIT_RTPRIO */
    p->start_tick = ticks;
    p->tgid = p->pid;
    p->state = P_EMBRYO;
    return p;
}

/* ---- the shared parts ---- */

struct mm *mm_new(void)
{
    struct mm *m = kzalloc(sizeof *m);
    if (!m)
        return 0;
    m->refs = 1;
    if (uvm_space_new(m) < 0) {
        kfree(m);
        return 0;
    }
    return m;
}

/* the program an address space runs: held, and not to be written */
static void mm_set_exe(struct mm *m, struct inode *ip, struct mount *mnt)
{
    if (ip) {
        inode_hold(ip);
        ip->execs++;
    }
    if (m->exe) {
        m->exe->execs--;
        inode_drop(m->exe);
    }
    m->exe = ip;
    mount_hold(mnt);
    mount_drop(m->exe_mnt);
    m->exe_mnt = mnt;
}

static void mm_put(struct mm *m);

/* Another process's memory, held while a debugger or /proc/<pid>/mem
   works on it across sleeps: it cannot be freed, so a process that exits
   or execs meanwhile is noticed (its mm is no longer this one), never an
   mm at the same address (ticket 0023). */
struct mm *mm_hold(struct proc *p)
{
    struct mm *m = p->mm;
    if (m)
        m->refs++;
    return m;
}

void mm_drop(struct mm *m)
{
    mm_put(m);
}

/* the caller is not running on m's page tables */
static void mm_put(struct mm *m)
{
    if (!m || --m->refs > 0)
        return;
    uvm_space_free(m);
    uvm_free_list(m->vmas);
    mm_set_exe(m, 0, 0);
    kfree(m);
}

/* room for descriptor fd (kmalloc does not sleep: the table is as the
   caller saw it, but for where its arrays are) */
int fdtab_grow(struct fdtable *t, int fd)
{
    if (fd < t->max)
        return 0;
    int n = t->max ? t->max : NFILE_FIRST;
    while (n <= fd)
        n *= 2;
    struct file **f = kzalloc((uint64_t)n * (sizeof *f + 2));
    if (!f)
        return -ENOMEM;
    uint8_t *c = (uint8_t *)(f + n);
    if (t->max) {
        memcpy(f, t->files, (uint64_t)t->max * sizeof *f);
        memcpy(c, t->cloexec, (uint64_t)t->max);
        memcpy(c + n, t->reserved, (uint64_t)t->max);
        kfree(t->files);
    }
    t->files = f;
    t->cloexec = c;
    t->reserved = c + n;
    t->max = n;
    return 0;
}

int fdtab_find(struct fdtable *t, int lowest, int limit)
{
    int fd = lowest > t->next ? lowest : t->next;
    while (fd < t->max && fd < limit && (t->files[fd] || t->reserved[fd]))
        fd++;
    if (fd >= limit)
        return -EMFILE;
    if (fdtab_grow(t, fd) < 0)
        return -ENOMEM;
    if (lowest <= t->next)
        t->next = fd;
    return fd;
}

void fdtab_clear(struct fdtable *t, int fd)
{
    t->files[fd] = 0;
    t->cloexec[fd] = 0;
    t->reserved[fd] = 0;
    if (fd < t->next)
        t->next = fd;
}

static struct fdtable *fdt_copy(struct fdtable *src)
{
    struct fdtable *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    int top = src ? src->max - 1 : 0;   /* (a table as large as what is open asks for) */
    while (top > 0 && !src->files[top])
        top--;
    if (fdtab_grow(t, top) < 0) {
        kfree(t);
        return 0;
    }
    t->refs = 1;
    if (src)
        for (int i = 0; i <= top; i++)
            if (src->files[i]) {
                t->files[i] = file_dup(src->files[i]);
                t->cloexec[i] = src->cloexec[i];
            }
    return t;
}

/* open descriptors past what fs.nr_open allows now (Linux's tables grow by
   64): a copy of the table is EMFILE */
static int fdt_over(struct fdtable *t)
{
    for (int i = (sysctl_nr_open + 63) / 64 * 64; i < t->max; i++)
        if (t->files[i])
            return 1;
    return 0;
}

void fdt_put(struct fdtable *t)
{
    if (!t || --t->refs > 0)
        return;
    for (int i = 0; i < t->max; i++)
        if (t->files[i])
            file_close(t->files[i]);
    kfree(t->files);
    kfree(t);
}

static struct sighand *sighand_copy(struct sighand *src)
{
    struct sighand *h = kzalloc(sizeof *h);
    if (!h)
        return 0;
    h->refs = 1;
    if (src)
        memcpy(h->act, src->act, sizeof h->act);
    return h;
}

static void sighand_put(struct sighand *h)
{
    if (h && --h->refs == 0)
        kfree(h);
}

struct proc *proc_leader(struct proc *p)
{
    if (p->tgid == p->pid)
        return p;
    for (struct proc *q = pid_hash[(unsigned)p->tgid % PID_HASH]; q; q = q->pid_next)
        if (q->pid == p->tgid && q->state != P_UNUSED)
            return q;
    return p;
}

static struct proc *reaper_for(struct proc *l);

static int live(struct proc *q)
{
    return q->state != P_UNUSED && q->state != P_EMBRYO && q->state != P_ZOMBIE;
}

/* threads of process tgid still running, other than except */
static int group_alive(int tgid, struct proc *except)
{
    int n = 0;
    for (int i = 0; i < proc_hi; i++)
        if (&procs[i] != except && procs[i].tgid == tgid && live(&procs[i]))
            n++;
    return n;
}

/* does child q's exit leave nothing to wait for? Its parent ignores SIGCHLD
   or said SA_NOCLDWAIT. (They stayed zombies until the parent's own exit: a
   server that ignores it filled the process table.) */
static int unwaited(struct proc *q)
{
    struct sighand *h = q->parent ? q->parent->sighand : 0;
    return h && q->exit_signal == SIGCHLD &&
           (h->act[SIGCHLD].handler == SIG_IGN || (h->act[SIGCHLD].flags & SA_NOCLDWAIT));
}

static void vfork_release(struct proc *p)
{
    if (p->vfork_parent) {
        p->vfork_parent->vfork_done = 1;
        wakeup(&p->vfork_parent->vfork_done);
        p->vfork_parent = 0;
    }
}

static void proc_free(struct proc *p)
{
    if (p->state == P_UNUSED) {
        kprintf("rainyday: pid %d's slot freed twice (left alone)\n", p->pid);
        return;                         /* (a second time on the free stack: two threads in one slot) */
    }
    while (__atomic_load_n(&p->on_cpu, __ATOMIC_ACQUIRE))
        cpu_relax();                    /* (its last switch away still on its stack, on another CPU: 0192) */
    landlock_release(p);                /* (a zombie keeps its domain: who may signal it) */
    pidns_release(p);
    procfs_remove(p->pid);
    fdt_put(p->fdt);
    p->fdt = 0;
    ns_exit(p);
    sighand_put(p->sighand);
    p->sighand = 0;
    groups_drop(p->groups);
    p->groups = 0;
    p->ngroups = 0;
    signal_drop_queued(p, ~0ull);
    kfree(p->kstack);
    p->kstack = 0;
    for (int i = 0; i < 4; i++) {
        kfree(p->ustr[i]);
        p->ustr[i] = 0;
    }
    fd_release_held(p);
    kfree(p->held);
    p->held = 0;
    p->held_max = 0;
    spin_lock(&sched_lock);
    rq_remove(p);
    spin_unlock(&sched_lock);
    tl_remove(p);
    pid_hash_remove(p);
    futex_forget(p);
    p->state = P_UNUSED;
    free_slots[++free_top] = (int)(p - procs);
    fs_sweep();                         /* (the last in a removed directory, or in a container's mounts?) */
}

/* a pid from user space, as the caller's pid namespace numbers it */
struct proc *proc_find_user(int vpid)
{
    return vpid > 0 ? proc_find(pid_global(vpid)) : 0;
}

struct proc *proc_find(int pid)
{
    for (struct proc *q = pid_hash[(unsigned)pid % PID_HASH]; q; q = q->pid_next)
        if (q->pid == pid && q->state != P_UNUSED && q->state != P_EMBRYO)
            return q;
    return 0;
}

/* ---- scheduling ---------------------------------------------------- */

static void (*deferred[32])(void);
static volatile uint32_t deferred_pending;

int defer_register(void (*fn)(void))
{
    for (int i = 0; i < 32; i++)
        if (!deferred[i] || deferred[i] == fn) {
            deferred[i] = fn;
            return i;
        }
    return -1;
}

void defer_raise(int bit)
{
    uint32_t v;
    do
        v = deferred_pending;
    while (cmpxchg32(&deferred_pending, v, v | 1u << bit) != v);
    this_cpu->need_resched = 1;
}

static void run_deferred(void)
{
    uint32_t v;
    do
        v = deferred_pending;
    while (cmpxchg32(&deferred_pending, v, 0) != v);
    for (int i = 0; v; i++, v >>= 1)
        if ((v & 1) && deferred[i])
            deferred[i]();
}

/* an idle CPU's wait before it halts: 1 if work came meanwhile (the
   arch's; none: halt at once) */
__attribute__((weak)) int idle_poll(void) { return 0; }

/* CONFIG_BIGLOCK=n (0192 step 3): the loop runs without the big lock, so
   CPUs pick and switch at once; the run queue is sched_lock's. A process
   lets the lock go in sched() and takes it again when it runs on; on_cpu
   keeps a process that is switching away from being run elsewhere before
   its context is saved. With the lock (y) the loop holds it throughout. */
void scheduler(void)
{
    struct cpu *c = this_cpu;           /* (the loop stays on its CPU) */
    uint64_t me = 1ULL << cpu_index();
    c->cur = 0;
    if (FINE_LOCKS && bkl_mine())
        bkl_unlock();                   /* (a CPU's start, the boot CPU's after main) */
    for (;;) {
        if (deferred_pending) {
            if (FINE_LOCKS)
                bkl_lock();
            run_deferred();
            if (FINE_LOCKS)
                bkl_unlock();
        }
        /* real time first: of the runnable FIFO and RR threads, the
           highest priority, the first queued among equals (round robin:
           one that yields is queued again at the end); threads no longer
           runnable leave the queue here */
        struct proc *p = 0, *first = 0, *n;
        int best = 0;
        spin_lock(&sched_lock);
        for (struct proc *q = rq_head; q; q = n) {
            n = q->rq_next;
            if (q->state != P_RUNNABLE) {
                rq_remove(q);
                continue;
            }
            if (__atomic_load_n(&q->on_cpu, __ATOMIC_ACQUIRE))
                continue;               /* (still switching away elsewhere: its CPU picks it next; acquire:
                                           a 0 seen means its saved context is seen too, on weak ports) */
            if (q->rt_prio > best && (!q->cpus_allowed || (q->cpus_allowed & me))) {
                best = q->rt_prio;
                p = q;
            }
        }
        /* round robin, in the queue's order; a process with a positive
           nice passes up nice / 3 turns, on average (each step of it
           tells), while another can run: nice 19 runs about one in 7 */
        for (struct proc *q = rq_head; !p && q; q = q->rq_next) {
            if ((q->cpus_allowed && !(q->cpus_allowed & me)) || __atomic_load_n(&q->on_cpu, __ATOMIC_ACQUIRE))
                continue;
            if (!first)
                first = q;
            if (q->nice > 0 && q->sched_skip < (q->nice + (int)(q->sched_turn % 3)) / 3) {
                q->sched_skip++;
                continue;
            }
            q->sched_skip = 0;
            q->sched_turn++;
            p = q;
        }
        if (!p)
            p = first;
        if (!p) {
            spin_unlock(&sched_lock);
            /* nothing to run: off any process's page tables (they may be
               freed), and the lock free while halted */
            uvm_leave();
            kprof_hold(0, 0);
            if (FINE_LOCKS) {
                /* idle first, then one more look: a wake after it kicks
                   this CPU (smp_kick), one before it is seen here; the
                   halt takes the kick's interrupt even if it came first */
                __atomic_store_n(&c->idle, 1, __ATOMIC_SEQ_CST);
                if (!proc_any_runnable(me) && !idle_poll())
                    irq_enable_and_halt();
                __atomic_store_n(&c->idle, 0, __ATOMIC_SEQ_CST);
                kprof_hold(0, KPROF_HOLD_SCHED);
                continue;
            }
            c->idle = 1;
            bkl_unlock();
            if (!idle_poll())           /* (a while awake first: work handed over soon skips the halt) */
                irq_enable_and_halt();
            bkl_lock();
            kprof_hold(0, KPROF_HOLD_SCHED);
            c->idle = 0;
            continue;
        }
        rq_remove(p);
        p->state = P_RUNNING;
        p->on_cpu = 1;
        spin_unlock(&sched_lock);
        c->cur = p;
        c->need_resched = 0;
        p->slice_left = p->nice < 0 ? 1 + (-p->nice + (int)(p->sched_turn % 4)) / 4 : 1;     /* -20: 6 ticks, -1: 5 in 4 turns */
        if (p->rt_prio)                 /* FIFO: until it blocks; RR: 100 ms */
            p->slice_left = (p->policy & 0xFF) == 1 ? 0x7FFFFFFF : HZ / 10;
        uvm_switch(p->mm);
        cpu_set_kernel_stack(p->kstack_top);
        arch_switch_in(p);
        idle_stolen();
        p->acct_since = clock_ns();
        kprof_hold(p, (int64_t)p->orig_nr >= 0 ? KPROF_HOLD_SYS + (int)p->orig_nr : KPROF_HOLD_TRAP + 255);
        swtch(&c->sched_ctx, p->ctx);
        c->cur = 0;
        int again = FINE_LOCKS && __atomic_load_n(&p->state, __ATOMIC_RELAXED) == P_RUNNABLE;
        int reap = p->state == P_ZOMBIE && p->reap_self;
        __atomic_store_n(&p->on_cpu, 0, __ATOMIC_RELEASE);     /* (its context saved: it may run anywhere now) */
        if (reap) {
            if (FINE_LOCKS)
                bkl_lock();
            proc_free(p);               /* off its stack now */
            if (FINE_LOCKS)
                bkl_unlock();
        } else if (again) {
            smp_kick();                 /* (woken while it switched away: an idle CPU may take it) */
        }
    }
}

void sched(void)
{
    struct proc *p = current;
    kstack_check(p);
    acct_kernel(p);
    arch_switch_out(p);
    kprof_hold(0, KPROF_HOLD_SCHED);
    int held = FINE_LOCKS && bkl_mine();
    if (held)
        bkl_unlock();                   /* (its state saved above, under the lock: 0192 step 3) */
    swtch(&p->ctx, this_cpu->sched_ctx);
    if (held)
        bkl_lock();                     /* (on whichever CPU it runs on now) */
}

void yield(void)
{
    bkl_handover();                     /* (before it is runnable: no other CPU may take it up meanwhile) */
    proc_runnable(current);
    sched();
}

int syscall_break(void)
{
    /* a system call runs with interrupts off (SYSCALL masks IF): the
       timer's work done here instead, from the clock (alarms raised,
       sleepers woken, this process charged and its slice ended), as its
       interrupt would; with no fine clock it would count a tick a call */
    if (clock_fine())
        timer_tick(0);
    if (this_cpu->need_resched) {
        this_cpu->need_resched = 0;
        yield();
    } else {
        bkl_handover();                 /* (others' system calls a share meanwhile, if any wait: 0170) */
    }
    if (!signal_pending(current))
        return 0;
    return (current->sig_pending & SIGBIT(SIGKILL)) ? 2 : 1;
}

/* Sleepers are kept in lists by a hash of what they wait for, so that a
   wakeup looks at those and not at the whole table (a pipe wakes on
   every read and write: ticket 0060). A sleeper links itself in before it
   sleeps and out once it runs again, however it was woken (a wakeup, a
   signal, its time, a futex): so a list holds only processes inside one
   of these three functions. */
#define WAIT_HASH 64
static struct proc *waitq[WAIT_HASH];

static unsigned whash(void *chan)
{
    uintptr_t x = (uintptr_t)chan;
    return (unsigned)((x >> 3) ^ (x >> 11) ^ (x >> 19)) % WAIT_HASH;
}

static void wait_link(struct proc *p, void *chan)
{
    unsigned h = whash(chan);
    p->chan = chan;
    p->wprev = 0;
    p->wnext = waitq[h];
    if (waitq[h])
        waitq[h]->wprev = p;
    waitq[h] = p;
    p->wlinked = 1;
}

static void wait_unlink(struct proc *p)
{
    if (p->wlinked) {
        if (p->wprev)
            p->wprev->wnext = p->wnext;
        else
            waitq[whash(p->chan)] = p->wnext;
        if (p->wnext)
            p->wnext->wprev = p->wprev;
        p->wnext = p->wprev = 0;
        p->wlinked = 0;
    }
    p->chan = 0;
}

int sleep_until(void *chan, uint64_t tick)
{
    return sleep_until_flag(chan, tick, 0);
}

/* the same, not at all if *flag is set (checked under sched_lock, where a
   wake without the big lock sets it: futex.c) */
int sleep_until_flag(void *chan, uint64_t tick, volatile int *flag)
{
    struct proc *p = current;
    if (signal_pending(p))
        return -EINTR;
    p->wake_tick = tick;
    p->wake_ns = tick && tick == p->hr_tick ? p->hr_ns : 0;   /* (this call's own timeout: its exact end) */
    if (!FINE_LOCKS || bkl_mine())
        proc_deadline(p);               /* (the timer list is the big lock's) */
    else if (tick)
        panic("sleep_until_flag: a timeout without the big lock");  /* (it would be dropped: 0192 n) */
    spin_lock(&sched_lock);
    if ((flag && *flag) || signal_pending(p)) {
        /* (again under the lock: a signal sent since the look above
           finds this one not yet asleep, and wakes nobody) */
        int sig = !(flag && *flag);
        spin_unlock(&sched_lock);
        p->wake_tick = 0;
        p->wake_ns = 0;
        return sig ? -EINTR : 0;
    }
    wait_link(p, chan);
    p->state = P_SLEEPING;
    spin_unlock(&sched_lock);
    sched();
    spin_lock(&sched_lock);
    wait_unlink(p);
    spin_unlock(&sched_lock);
    p->wake_tick = 0;
    p->wake_ns = 0;
    return signal_pending(p) ? -EINTR : 0;
}

/* a sleep signals do not end (the caller loops on its condition) */
void sleep_nointr(void *chan)
{
    struct proc *p = current;
    p->nointr = 1;
    spin_lock(&sched_lock);
    wait_link(p, chan);
    p->state = P_SLEEPING;
    spin_unlock(&sched_lock);
    sched();
    p->nointr = 0;
    spin_lock(&sched_lock);
    wait_unlink(p);
    spin_unlock(&sched_lock);
}

/* the same, with a time limit: for a wait the caller must sit out
   (a device's reset) even with a signal pending, as when it exits */
void sleep_nointr_until(void *chan, uint64_t tick)
{
    struct proc *p = current;
    p->wake_tick = tick;
    proc_deadline(p);
    p->nointr = 1;
    spin_lock(&sched_lock);
    wait_link(p, chan);
    p->state = P_SLEEPING;
    spin_unlock(&sched_lock);
    sched();
    p->nointr = 0;
    spin_lock(&sched_lock);
    wait_unlink(p);
    spin_unlock(&sched_lock);
    p->wake_tick = 0;
}

int sleep_killable(void *chan) { return sleep_killable_ns(chan, 0); }

int sleep_killable_ns(void *chan, uint64_t until)
{
    struct proc *p = current;
    if (p->sig_pending & SIGBIT(SIGKILL))
        return -EINTR;
    p->killable = 1;
    if (until) {
        p->wake_tick = until / (1000000000 / HZ) + 1;
        p->wake_ns = until;
        proc_deadline(p);
    }
    spin_lock(&sched_lock);
    wait_link(p, chan);
    p->state = P_SLEEPING;
    spin_unlock(&sched_lock);
    sched();
    p->killable = 0;
    if (until)
        p->wake_tick = p->wake_ns = 0;
    spin_lock(&sched_lock);
    wait_unlink(p);
    spin_unlock(&sched_lock);
    return (p->sig_pending & SIGBIT(SIGKILL)) ? -EINTR : 0;
}

int sleep_on(void *chan)
{
    return sleep_until(chan, 0);
}

void wakeup(void *chan)
{
    if (kprof_on && chan == &poll_chan)  /* who wakes every poller: by the caller's place */
        kprof_add(0, KPROF_WAKE | (int)((uint64_t)(unsigned long)__builtin_return_address(0) & 0x3FFFFFF), 0);
    spin_lock(&sched_lock);
    for (struct proc *p = waitq[whash(chan)]; p; p = p->wnext)
        if (p->chan == chan && p->state == P_SLEEPING)
            proc_runnable_locked(p);
    spin_unlock(&sched_lock);
}

/* one of chan's sleepers, the longest asleep there (the list's last: a
   sleeper links itself in at the head), where each takes one piece of work
   and wakes the next if more is left (dri-host's readers: 0087) */
void wakeup_one(void *chan)
{
    struct proc *one = 0;
    spin_lock(&sched_lock);
    for (struct proc *p = waitq[whash(chan)]; p; p = p->wnext)
        if (p->chan == chan && p->state == P_SLEEPING)
            one = p;
    if (one)
        proc_runnable_locked(one);
    spin_unlock(&sched_lock);
}

static uint64_t poll_bit(const void *obj)
{
    return 1ULL << (((uint64_t)(unsigned long)obj >> 4) * 0x9E3779B97F4A7C15ULL >> 58);
}

void poll_key(const void *obj)
{
    if (current)
        current->poll_keys |= poll_bit(obj);
}

void poll_key_all(void)
{
    if (current)
        current->poll_keys = ~0ULL;
}

void poll_wake_key(const void *obj)
{
    uint64_t bit = poll_bit(obj);
    spin_lock(&sched_lock);
    for (struct proc *p = waitq[whash(&poll_chan)]; p; p = p->wnext)
        if (p->chan == &poll_chan && p->state == P_SLEEPING && (!p->poll_keyed || (p->poll_keys & bit)))
            proc_runnable_locked(p);
    spin_unlock(&sched_lock);
}

int poll_sleep(uint64_t deadline)
{
    struct proc *p = current;
    p->poll_keyed = 1;
    int r = sleep_until(&poll_chan, deadline);
    p->poll_keyed = 0;
    p->poll_keys = 0;
    return r;
}

/* CPU time, measured with the clock (the cycle counter, once measured)
   where the kernel is entered and left and where processes switch: from a
   return to user mode until the next way in is user time; from there, or
   from being switched to, until the return or the switch away is system
   time. The timer's interrupts cannot sample it, as they do not come while
   the kernel runs. */

#ifndef ARCH_STEAL_NS
static uint64_t arch_steal_ns(int cpu) { (void)cpu; return 0; }
#endif
/* each CPU's: the host's count when last looked at, and all since the start */
static struct { uint64_t seen, sum; } steal[MAXCPU];

/* of the d ns past on this CPU, those that were its own: without what the
   host took of them (which went as the program's before: twice its time
   and more on a full host). look: only asked, nothing noted */
static uint64_t own_time(uint64_t d, int look)
{
    int cpu = cpu_index();
    uint64_t at = arch_steal_ns(cpu), took = at - steal[cpu].seen;
    if ((int64_t)took < 0)              /* (counted from 0 again: another host) */
        steal[cpu].seen = at, took = 0;
    if (took > d && !look)              /* (taken since the clock was read: the next interval's) */
        took = d;
    if (!look) {
        steal[cpu].seen += took;
        *(volatile uint64_t *)&steal[cpu].sum += took;
    }
    return d > took ? d - took : 0;
}

uint64_t stolen_most(void)
{
    uint64_t most = 0;
    for (int i = 0; i < MAXCPU; i++) {
        uint64_t s = *(volatile uint64_t *)&steal[i].sum;
        if (s > most)
            most = s;
    }
    return most;
}

/* a process switched to: what was taken before is not its */
static void idle_stolen(void)
{
    int cpu = cpu_index();
    uint64_t at = arch_steal_ns(cpu), took = at - steal[cpu].seen;
    steal[cpu].seen = at;
    if ((int64_t)took > 0)
        *(volatile uint64_t *)&steal[cpu].sum += took;
}

void acct_enter(struct proc *p)
{
    uint64_t now = clock_ns(), d = own_time(now - p->acct_since, 0);
    /* (not under the lock: volatile, so that a 32-bit CPU too writes each
       at once, never a half that another CPU reads) */
    *(volatile uint64_t *)&p->utime += d;
    *(volatile uint64_t *)&this_cpu->user_ns += d;
    *(volatile uint64_t *)&p->acct_since = now;
}

void acct_kernel(struct proc *p)
{
    uint64_t now = clock_ns(), d = own_time(now - p->acct_since, 0);
    p->stime += d;
    this_cpu->sys_ns += d;
    p->acct_since = now;
}

/* the CPU-time interval timers, on the process's first thread */
static uint64_t itimer_clock(struct proc *l, int which)
{
    uint64_t u, s;
    proc_times(l, &u, &s);
    return which == 0 ? u : u + s;
}

void itimer_cpu_get(struct proc *l, int which, uint64_t *value, uint64_t *interval)
{
    uint64_t at = l->itv_at[which], now = itimer_clock(l, which);
    *interval = l->itv_interval[which];
    *value = !at ? 0 : at > now ? at - now : 1;
}

void itimer_cpu_set(struct proc *l, int which, uint64_t value, uint64_t interval)
{
    l->itv_at[which] = value ? itimer_clock(l, which) + value : 0;
    l->itv_interval[which] = value ? interval : 0;
}

/* at each tick, for the running process: its CPU-time interval timers
   (SIGVTALRM, SIGPROF) and RLIMIT_CPU (SIGXCPU at the soft limit and each
   second after, SIGKILL at the hard one) */
static void cpu_limits(struct proc *p)
{
    int limited = p->rlim[0].cur != ~0ULL || p->rlim[0].max != ~0ULL;
    struct proc *l = proc_leader(p);
    if (!limited && !l->itv_at[0] && !l->itv_at[1])
        return;
    uint64_t u, s;
    proc_times(l, &u, &s);
    uint64_t now[2] = { u, u + s };
    static const int sigs[2] = { SIGVTALRM, SIGPROF };
    for (int w = 0; w < 2; w++) {
        uint64_t at = l->itv_at[w];
        if (!at || now[w] < at)
            continue;
        uint64_t iv = l->itv_interval[w];
        if (iv) {
            at += iv;
            if (at <= now[w])
                at = now[w] + iv;
        }
        l->itv_at[w] = iv ? at : 0;
        signal_send_process(l, sigs[w]);
    }
    if (limited) {
        uint64_t sec = (u + s) / 1000000000;
        if (sec >= p->rlim[0].max) {
            signal_send_process(l, SIGKILL);
        } else if (sec >= p->rlim[0].cur && sec >= l->xcpu_next) {
            signal_send_process(l, SIGXCPU);
            l->xcpu_next = sec + 1;
        }
    }
}

void cpu_times(int cpu, uint64_t *user, uint64_t *sys, uint64_t *idle, uint64_t *stolen)
{
    uint64_t now = clock_ns();
    *user = *sys = *idle = *stolen = 0;
    for (int i = 0; i < MAXCPU; i++) {
        struct cpu *c = &cpus[i];
        if (!c->online || (cpu >= 0 && i != cpu))
            continue;
        uint64_t up = now - c->since, took = arch_steal_ns(i) - *(volatile uint64_t *)&steal[i].seen;
        /* (and what an idle one has not looked at yet) */
        took = steal[i].sum + ((int64_t)took > 0 ? took : 0);
        uint64_t busy = c->user_ns + c->sys_ns + took;
        *user += c->user_ns;
        *sys += c->sys_ns;
        *stolen += took;
        *idle += up > busy ? up - busy : 0;
    }
}

/* The timer's interrupt. Once the cycle counter is measured, ticks follow
   it, not the interrupts: a virtual machine's host may deliver ticks it
   held back in a quick burst (or drop them), and a timeout counted in
   interrupts would then end early (or late). So an interrupt advances
   ticks by the tick periods that have really passed: none, one, or more. */
static void ticks_work(uint64_t n);

/* The tick count up to the clock, and what falls due with it: on every
   timer interrupt, and whenever a CPU takes the kernel lock (with several
   CPUs one may hold the lock, another wait for it with interrupts off,
   and neither take its timer's interrupt for a while: a deadline counted
   from a count left behind would end early). */
void ticks_catch_up(void)
{
    if (!clock_fine())
        return;
    uint64_t real = clock_ns() / (1000000000 / HZ);
    if (real > ticks) {
        uint64_t n = real - ticks;
        ticks = real;
        vdso_tick(real);
        ticks_work(n);
    }
}

void timer_tick(int from_user)
{
    /* every CPU's timer ticks: the global work is done once for each
       tick (ticks_catch_up); each CPU charges its own process for its own
       share (mine) of the time */
    struct cpu *c = this_cpu;
    (void)from_user;
    uint64_t mine = 1;
    if (clock_fine()) {
        uint64_t real = clock_ns() / (1000000000 / HZ);
        mine = real > c->ticks ? real - c->ticks : 0;
        if (mine)
            c->ticks = real;
        ticks_catch_up();
    } else {
        ticks++;
        vdso_tick(ticks);
        ticks_work(1);
    }
    hr_expire();                        /* (between ticks too: the timer is armed for them) */
    if (current && mine)
        cpu_limits(current);
    if (!current || (current->slice_left -= (int)mine) <= 0)
        c->need_resched = 1;
}

static void ticks_work(uint64_t n)
{
    hr_expire();
    if (ticks >= next_due) {            /* (the earliest deadline: due) */
        next_due = ~0ULL;
        struct proc *nx;
        for (struct proc *p = tl_head; p; p = nx) {
            nx = p->tl_next;
            if (p->state == P_SLEEPING && p->wake_tick && ticks >= p->wake_tick) {
                proc_wake_sleeper(p);   /* (the same) */
                this_cpu->need_resched = 1;
            }
            if (p->alarm_tick && ticks >= p->alarm_tick) {
                p->alarm_tick = p->alarm_interval ? ticks + p->alarm_interval : 0;
                if (live(p))
                    signal_send_process(p, SIGALRM);
                else
                    p->alarm_tick = 0;
            }
            /* still to come: kept (a timeout passed, the sleeper not yet
               back to clear it: looked at again next tick) */
            uint64_t d = due_of(p);
            if (!d)
                tl_remove(p);
            else if (d < next_due)
                next_due = d;
        }
    }
    psi_tick(n);                        /* (pressure and the load average: each thread looked at) */
    net_timer();
    event_tick();
    ptimer_tick();
    for (uint64_t i = 0; i < n; i++)
        timex_tick();
}

/* On every way back to user mode: let others run, then deliver signals. */
static void kthread_main(struct proc *p) __attribute__((noreturn));

void user_return(struct trapframe *tf)
{
    struct proc *p = current;
    if (FINE_LOCKS && !p->nolock && !bkl_mine())
        bkl_lock();                     /* (a first run, from a scheduler without the lock: 0192 step 3) */
    if (p->nolock) {                    /* (a call that ran without the lock: 0192) */
        p->nolock = 0;
        if (!this_cpu->need_resched && !signal_pending(p) && !p->set_child_tid && !p->kfn) {
            acct_kernel(p);             /* (its own and this CPU's counters; interrupts are off) */
            return;
        }
        bkl_lock();                     /* work to do: the usual way out */
    }
    if (p->kfn && !p->kuser)
        kthread_main(p);                /* (a kernel thread's first run: its work, never user mode) */
    if (p->kfn) {                       /* (a process the kernel starts: it execs here, its own) */
        void (*fn)(void *) = p->kfn;
        p->kfn = 0;
        fn(p->karg);                    /* (its exec filled in tf; on failure it exits) */
    }
    if (p->set_child_tid) {             /* in its own memory: copy-on-write is resolved here */
        int32_t tid = pid_nr_ns(p->pid, pidns_active(p));
        put_user(tid, p->set_child_tid);        /* (a bad address: not written) */
        p->set_child_tid = 0;
    }
    if (this_cpu->need_resched) {
        this_cpu->need_resched = 0;
        yield();
    }
    if (p->mem_high)
        memcg_high_wait();              /* (memory.high: cache given back, or a sleep) */
    if (cgroup_cpu_quotas)
        cgroup_cpu_wait();              /* (cpu.max, cpu.weight: held here once its cgroup's time is used up, or it is ahead) */
    if (p->freeze_kick || cgroup_freezing)
        cgroup_freeze_wait(tf);         /* (cgroup.freeze: stopped here until thawed or killed) */
    if (p->pt_flags & PT_INTERRUPT)
        ptrace_user_return(tf);
    rulsw_user_return(tf);              /* (NOT stopping an NT thread: nothing without CONFIG_RULSW) */
    signal_deliver(tf);
    if (!tf_pc_ok(tf)) {
        /* (sigreturn, exec and ptrace check it; this is the backstop:
           a bad one would fault in the kernel on the way out) */
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d (%s): return to a bad address\n", p->pid, p->name);
        proc_kill_self(SIGSEGV);
    }
    acct_kernel(p);                     /* user time from here */
    invariants_check();                 /* (invariants=N: the core looked at, under the lock) */
    if (zero_watch_on)
        zero_watch("return", (long)p->orig_nr);
    smp_kick();
    kprof_hold(0, 0);
    bkl_unlock();                       /* (interrupts stay off until iretq) */
}

/* ---- the first process --------------------------------------------- */

static char *const init_envp[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "HOME=/",
                                   "TERM=vt100", 0 };

static void start_user(struct proc *p, uint64_t entry, uint64_t user_rsp)
{
    struct trapframe *tf = p->tf;
    memset(tf, 0, sizeof *tf);
    tf_start_user(tf, entry, user_rsp);
}

/* ---- exit and wait ------------------------------------------------- */

/* a robust futex the dying thread holds: FUTEX_OWNER_DIED, and a waiter woken */
static void owner_died(struct proc *p, unsigned long uaddr)
{
    if (p != current)                   /* (its own exit: the word is in its memory) */
        return;
    uint32_t v, seen;
    if (get_user_u32(&v, uaddr))
        return;
    for (;; v = seen) {                 /* (a locker on another CPU may be setting FUTEX_WAITERS) */
        if ((v & 0x3FFFFFFF) != (uint32_t)pid_nr_ns(p->pid, pidns_active(p)))
            return;                     /* (the tid as its own pid namespace numbers it) */
        if (cmpxchg_user_u32(uaddr, v, (v & 0x80000000) | 0x40000000, &seen))
            return;
        if (seen == v)
            break;
    }
    if (v & 0x80000000)                 /* FUTEX_WAITERS */
        futex_wake(p, uaddr, 1);
}

/* the robust list: struct robust_list_head { next, futex_offset,
   list_op_pending }, each entry's futex at entry + offset (bit 0: PI) */
static void robust_exit(struct proc *p)
{
    uint64_t head = p->robust_head;
    if (!head || !p->mm)
        return;
    uint8_t h[3 * UWORD], w[UWORD];
    if (copy_from_user(h, head, sizeof h))
        return;
    int64_t off = arg_long(get_word(h + UWORD));
    uint64_t pending = get_word(h + 2 * UWORD) & ~1ULL;
    uint64_t e = get_word(h) & ~1ULL;
    for (int n = 0; e && e != head && n < 2048; n++) {
        if (copy_from_user(w, e, sizeof w))
            break;
        uint64_t next = get_word(w) & ~1ULL;
        if (e != pending)
            owner_died(p, e + (uint64_t)off);
        e = next;
    }
    if (pending)
        owner_died(p, pending + (uint64_t)off);
    p->robust_head = 0;
}

static void do_exit(int wstatus, int group) __attribute__((noreturn));
static void do_exit(int wstatus, int group)
{
    struct proc *p = current;
    struct proc *l = proc_leader(p);
    coredump_park(p);                   /* (another thread writes the core: this one's registers go in) */
    if (group) {
        /* the whole process goes: the other threads get SIGKILL */
        if (!l->group_exit) {
            l->group_exit = 1;
            l->group_status = wstatus;
        }
        for (int i = 0; i < proc_hi; i++)
            if (&procs[i] != p && procs[i].tgid == p->tgid && live(&procs[i]))
                signal_send(&procs[i], SIGKILL);
    }
    if (l->group_exit)
        wstatus = l->group_status;
    int last = group_alive(p->tgid, p) == 0;
    if (p == initproc) {
        int code = (wstatus & 0x7F) ? 128 + (wstatus & 0x7F) : (wstatus >> 8) & 0xFF;
        kprintf("rainyday: pid 1 exited with status %d\n", code);
        kernel_shutdown(code);
    }
    if (trace_name && (strcmp(trace_name, "all") == 0 || strcmp(trace_name, p->name) == 0))
        kprintf("trace: %d %s: exit %s %d\n", p->pid, p->name,
                (wstatus & 0x7F) ? "signal" : "status",
                (wstatus & 0x7F) ? (wstatus & 0x7F) : (wstatus >> 8) & 0xFF);
    ptrace_exit(p, wstatus);
    robust_exit(p);
    seccomp_release(p);
    keys_exit(p);
    cgroup_exit(p);
    /* a thread's exit wakes whoever joins it */
    int32_t zero = 0;
    if (p->clear_child_tid && p->mm->refs > 1 && put_user(zero, p->clear_child_tid) == 0)
        futex_wake(p, p->clear_child_tid, 1);
    vfork_release(p);
    fd_release_held(p);                 /* (an exit from inside a syscall) */
    fdt_put(p->fdt);
    p->fdt = 0;
    sighand_put(p->sighand);
    p->sighand = 0;
    p->cwd.mnt = p->root.mnt = 0;
    p->cwd.ip = p->root.ip = 0;
    /* the controlling process of a terminal hangs it up */
    if (last && l->ctty && l->sid == l->pid && l->ctty->sid == l->sid) {
        signal_send_group(l->ctty->fg_pgrp, SIGHUP);
        l->ctty->sid = 0;
    }
    if (last) {
        l->ctty = 0;
        p->ctty = 0;
        tty_proc_exit(p->tgid);         /* (a VT_SETMODE hold goes with it) */
    }
    /* free the user half from the kernel's own page tables, and with no
       mm of its own meanwhile: freeing a region may sleep (a file mapping
       written back to a FUSE server), and the switch back must not load
       the tables just freed */
    struct mm *m = p->mm;
    p->mm = 0;
    uvm_switch(0);
    mm_put(m);

    if (p != l) {                       /* a thread's time stays the process's */
        acct_kernel(p);
        l->gone_utime += p->utime;
        l->gone_stime += p->stime;
    }
    p->exit_status = wstatus;
    if (p->wlinked)                     /* (it exits running: out of every sleep) */
        panic("an exiting process still on a sleep list");
    p->state = P_ZOMBIE;
    if ((p != l || !p->parent) && !p->tracer)
        p->reap_self = 1;               /* a thread: nobody waits for it (but a tracer) */
    if (p->tracer) {
        int sig = wstatus & 0x7F;
        ptrace_notify(p, !sig ? 1 : (wstatus & 0x80) ? 3 : 2,
                      !sig ? (wstatus >> 8) & 0xFF : sig);
    }
    if (!last) {
        sched();
        panic("a zombie ran");
    }
    l->exit_status = wstatus;
    if (pidns_is_init(l)) {
        /* a pid namespace's init gone: all else in it goes, and nothing
           may join it any more */
        struct ns *ns = pidns_active(l);
        ns->pid.dead = 1;
        for (int i = 0; i < proc_hi; i++)
            if (live(&procs[i]) && procs[i].tgid != l->tgid && pidns_contains(ns, pidns_active(&procs[i])))
                signal_send(&procs[i], SIGKILL);
    }
    ptimer_drop(l->tgid);
    ipc_exit(l->tgid);
    wakeup(&poll_chan);                 /* pidfds */

    /* the orphans go to the nearest subreaper above in the same pid
       namespace, or to its init (the first one's: initproc) */
    struct proc *heir = reaper_for(l);
    for (struct proc *a = l->parent; a && a != heir; a = a->parent)
        if (a->child_subreaper && a->state != P_ZOMBIE && a->state != P_UNUSED &&
            pidns_active(a) == pidns_active(l)) {
            heir = a;
            break;
        }
    int orphan_zombie = 0;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].parent == l) {
            procs[i].parent = heir;
            if (procs[i].pdeathsig && procs[i].state != P_ZOMBIE) {
                struct ksiginfo k = { SI_USER, l->tgid, (int32_t)l->uid, 0, 0, 0, 0, 0, 0 };
                signal_send_process_info(&procs[i], procs[i].pdeathsig, &k);
            }
            procs[i].exit_signal = SIGCHLD;     /* (what the new parent knows, as Linux) */
            if (procs[i].state == P_ZOMBIE && !procs[i].tracer && unwaited(&procs[i]) &&
                !group_alive(procs[i].tgid, &procs[i])) {
                proc_free(&procs[i]);
                continue;
            }
            if (procs[i].state == P_ZOMBIE)
                orphan_zombie = 1;
            /* a stopped job nobody can continue any more: hang it up
               (a simplification of POSIX's orphaned process groups) */
            if (procs[i].state == P_STOPPED) {
                signal_send_group(procs[i].pgid, SIGHUP);
                signal_send_group(procs[i].pgid, SIGCONT);
            }
        }
    if (orphan_zombie) {
        wakeup(heir);
        if (heir != initproc) {
            struct ksiginfo k = { 1, 0, 0, 0, 0, 0, 0, 0, 0 };
            signal_send_process_info(heir, SIGCHLD, &k);
        }
    }

    if (l->parent) {
        int sig = l->exit_status & 0x7F;
        struct ksiginfo k = { !sig ? 1 : (l->exit_status & 0x80) ? 3 : 2, l->tgid, (int32_t)l->uid,
                              !sig ? (l->exit_status >> 8) & 0xFF : sig, 0, 0, 0, 0, 0 };
        struct proc *par = l->parent;
        if (l->exit_signal)
            signal_send_process_info(par, l->exit_signal, &k);   /* CLD_EXITED, KILLED, DUMPED */
        if (!l->tracer && unwaited(l)) {
            l->parent = 0;
            if (l == p)
                l->reap_self = 1;       /* (freed once off its stack) */
            else
                proc_free(l);
        }
        wakeup(par);                    /* (also then: a wait ends with ECHILD) */
    }
    sched();
    panic("a zombie ran");
}

/* who takes l's children: its pid namespace's init, unless l is that
   init (or it is gone): then the namespace above's, up to initproc */
static struct proc *reaper_for(struct proc *l)
{
    for (struct ns *ns = pidns_active(l); ns && ns->pid.level > 0; ns = ns->pid.parent) {
        struct proc *r = ns->pid.init ? proc_find(ns->pid.init) : 0;
        if (r && r->tgid != l->tgid && r->state != P_ZOMBIE)
            return r;
    }
    return initproc;
}

void proc_exit(int status)
{
    do_exit((status & 0xFF) << 8, 0);
}

void proc_exit_group(int status)
{
    do_exit((status & 0xFF) << 8, 1);
}

void proc_kill_self(int sig)
{
    int dumped = coredump(sig) ? 0x80 : 0;      /* (WCOREDUMP) */
    do_exit((sig & 0x7F) | dumped, 1);
}

void proc_kill_thread(int sig)
{
    do_exit(sig & 0x7F, 0);
}

#define WNOHANG    1
#define WUNTRACED  2
#define WCONTINUED 8

static int wait_match(struct proc *q, int pid, struct proc *p)
{
    if (pid > 0)
        return q->pid == pid;
    if (pid == -1)
        return 1;
    if (pid == 0)
        return q->pgid == p->pgid;
    return q->pgid == -pid;
}

/* a thread's times; the running one's include its kernel time so far */
void thread_times(struct proc *q, uint64_t *utime, uint64_t *stime)
{
    *utime = q->utime;
    *stime = q->stime;
    if (q == current)
        *stime += own_time(clock_ns() - q->acct_since, 1);
}

void proc_times(struct proc *l, uint64_t *utime, uint64_t *stime)
{
    *utime = l->gone_utime;
    *stime = l->gone_stime;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if ((q == l || (q->tgid == l->tgid && q->state != P_ZOMBIE)) && q->state != P_UNUSED &&
            q->state != P_EMBRYO) {
            uint64_t u, s;
            thread_times(q, &u, &s);
            *utime += u;
            *stime += s;
        }
    }
}

/* struct rusage: user and system time; the rest stays 0 */
void rusage_fill(void *ru, uint64_t utime, uint64_t stime)
{
    uint8_t *r = ru;
    memset(ru, 0, RUSAGE_SIZE);
    put_word(r, utime / 1000000000);
    put_word(r + UWORD, utime % 1000000000 / 1000);
    put_word(r + 2 * UWORD, stime / 1000000000);
    put_word(r + 3 * UWORD, stime % 1000000000 / 1000);
}

#define WSTOPPED   2                    /* = WUNTRACED */
#define WEXITED    4
#define WNOWAIT    0x01000000

/* what a wait found: a pid and its wait status, and for waitid the uid
   and how it ended (CLD_*) */
struct waited {
    int pid, status, code;
    uint32_t uid;
};

#define CLD_EXITED    1
#define CLD_KILLED    2
#define CLD_DUMPED    3
#define CLD_TRAPPED   4
#define CLD_STOPPED   5
#define CLD_CONTINUED 6

/* wait4 and waitid: 0 with w->pid 0 when WNOHANG finds nothing ready */
/* is q traced by a thread of me's process */
static int traced_by(struct proc *q, struct proc *me)
{
    struct proc *t = proc_find(q->tracer);
    return t && t->state != P_UNUSED && t->tgid == me->tgid;
}

/* the rusage a stop or a continue reports: the child's times so far */
static void ru_of(void *ru, struct proc *q)
{
    if (!ru)
        return;
    uint64_t u, s;
    proc_times(q, &u, &s);
    rusage_fill(ru, u + q->cutime, s + q->cstime);
}

static long do_wait(int pid, int options, struct waited *w, void *ru)
{
    struct proc *me = current, *p = proc_leader(current);
    for (int intr = 0;;) {
        int have = 0;
        for (int i = 0; i < proc_hi; i++) {
            struct proc *q = &procs[i];
            if (q->state == P_UNUSED || q->state == P_EMBRYO || !wait_match(q, pid, p))
                continue;
            int mine = q->tracer && traced_by(q, me);
            if (mine) {                 /* a tracee: its stops, and its exit, first */
                have = 1;
                w->uid = q->uid;
                if (q->pt_stopped && !q->pt_reported && q->state != P_ZOMBIE) {
                    if (!(options & WNOWAIT))
                        q->pt_reported = 1;
                    w->pid = pid_vnr(q->pid);  /* (before a reap frees its number) */
                    w->status = q->pt_status;
                    w->code = CLD_TRAPPED;
                    ru_of(ru, q);
                    return 0;
                }
                if (q->state == P_ZOMBIE && q->parent != p && (options & WEXITED) &&
                    !(q->pid == q->tgid && group_alive(q->tgid, q))) {
                    w->pid = pid_vnr(q->pid);  /* (before a reap frees its number) */
                    w->status = q->exit_status;
                    int sig = q->exit_status & 0x7F;
                    w->code = !sig ? CLD_EXITED : (q->exit_status & 0x80) ? CLD_DUMPED : CLD_KILLED;
                    ru_of(ru, q);
                    if (!(options & WNOWAIT)) {
                        q->tracer = 0;
                        if (!q->parent || unwaited(q))
                            proc_free(q);       /* a thread: the tracer reaps it */
                        else
                            wakeup(q->parent);  /* now its parent may */
                    }
                    return 0;
                }
            }
            if (q->parent != p)
                continue;
            /* __WALL: any; else __WCLONE: those whose exit sends something
               else than SIGCHLD, and without it the others only */
            if (!(options & 0x40000000) && !mine && (q->exit_signal != SIGCHLD) != (options < 0))
                continue;
            have = 1;
            w->uid = q->uid;
            if (q->state == P_ZOMBIE && q->tracer && !mine)
                continue;               /* its tracer hears of it first */
            if (q->state == P_ZOMBIE && !group_alive(q->tgid, q) && (options & WEXITED)) {
                w->pid = pid_vnr(q->pid);  /* (before a reap frees its number) */
                w->status = q->exit_status;
                int sig = q->exit_status & 0x7F;
                w->code = !sig ? CLD_EXITED : (q->exit_status & 0x80) ? CLD_DUMPED : CLD_KILLED;
                uint64_t u, s;
                proc_times(q, &u, &s);
                if (ru)
                    rusage_fill(ru, u + q->cutime, s + q->cstime);
                if (!(options & WNOWAIT)) {
                    p->cutime += u + q->cutime;
                    p->cstime += s + q->cstime;
                    proc_free(q);
                }
                return 0;
            }
            if (q->job_report == JOB_STOPPED && q->state == P_STOPPED && (options & WSTOPPED)) {
                if (!(options & WNOWAIT))
                    q->job_report = 0;
                w->pid = pid_vnr(q->pid);  /* (before a reap frees its number) */
                w->status = (q->stop_sig << 8) | 0x7F;
                w->code = CLD_STOPPED;
                ru_of(ru, q);
                return 0;
            }
            if (q->job_report == JOB_CONTINUED && (options & WCONTINUED)) {
                if (!(options & WNOWAIT))
                    q->job_report = 0;
                w->pid = pid_vnr(q->pid);  /* (before a reap frees its number) */
                w->status = 0xFFFF;
                w->code = CLD_CONTINUED;
                ru_of(ru, q);
                return 0;
            }
        }
        if (!have)
            return -ECHILD;
        if (options & WNOHANG) {
            w->pid = 0;
            return 0;
        }
        /* a signal: one more look, for the child whose exit sent it (EINTR
           only if the wait was for nothing, as Linux: LTP's clone301) */
        if (intr)
            return -EINTR;
        intr = sleep_on(p) < 0 || (me != p && signal_pending(me));
    }
}

/* a wait's pid (or -pgid) from the caller's numbering to the kernel's; one
   the caller cannot see matches nothing */
static int wait_id(int pid)
{
    if (pid > 0) {
        int g = pid_global(pid);
        return g ? g : 0x7FFFFFFF;
    }
    if (pid < -1) {
        int g = pid_global(-pid);
        return g ? -g : -0x7FFFFFFF;
    }
    return pid;
}

long proc_wait4(int pid, unsigned long status_va, int options, unsigned long rusage_va)
{
    struct proc *me = current;
    /* checked before: a bad buffer must not cost the child's status (a
       reap cannot be undone); still copied out through copy_to_user */
    if ((status_va && !uvm_range_ok(me, status_va, 4)) ||
        (rusage_va && !uvm_range_ok(me, rusage_va, RUSAGE_SIZE)))
        return -EFAULT;
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | 0xE0000000))  /* __WALL and kin */
        return -EINVAL;
    if (pid == (int)0x80000000)
        return -ESRCH;                  /* (INT_MIN: no group -INT_MIN, as Linux's kernel_wait4) */
    /* the rusage filled in here, copied out after: a write to the user
       may sleep, and a sibling thread reap the same child meanwhile */
    struct waited w;
    uint64_t ru[RUSAGE_SIZE / 8];
    long r = do_wait(wait_id(pid), options | WEXITED, &w, rusage_va ? ru : 0);
    if (r < 0)
        return r;
    if (w.pid && rusage_va && copy_to_user(rusage_va, ru, RUSAGE_SIZE))
        return -EFAULT;
    int32_t st = w.status;
    if (w.pid && status_va && put_user(st, status_va))
        return -EFAULT;
    return w.pid;
}

/* waitid(idtype, id, siginfo, options, rusage) */
#define P_ALL  0
#define P_PID  1
#define P_PGID 2

long proc_waitid(int idtype, int id, unsigned long info_va, int options, unsigned long rusage_va)
{
    struct proc *me = current;
    /* (checked before, as wait4's) */
    if ((info_va && !uvm_range_ok(me, info_va, 128)) ||
        (rusage_va && !uvm_range_ok(me, rusage_va, RUSAGE_SIZE)))
        return -EFAULT;
    if (options & ~(WNOHANG | WSTOPPED | WEXITED | WCONTINUED | WNOWAIT | 0xE0000000))
        return -EINVAL;
    if (!(options & (WEXITED | WSTOPPED | WCONTINUED)))
        return -EINVAL;
    int pid, nonblock = 0;
    switch (idtype) {
    case P_ALL:  pid = -1; break;
    case P_PID:  if (id <= 0) return -EINVAL; pid = wait_id(id); break;
    case P_PGID: if (id < 0) return -EINVAL; pid = id ? wait_id(-id) : 0; break;
    case 3: {                           /* P_PIDFD */
        int thread;
        pid = pidfd_target(id, &thread);
        if (pid < 0)
            return pid;
        if (thread)
            return -EINVAL;
        nonblock = (fd_get(id)->flags & 04000) != 0;   /* O_NONBLOCK: EAGAIN, not a wait */
        break;
    }
    default:     return -EINVAL;
    }
    struct waited w;
    uint64_t ru[RUSAGE_SIZE / 8];       /* (copied out after: as wait4's) */
    long r = do_wait(pid, options | (nonblock ? WNOHANG : 0), &w, rusage_va ? ru : 0);
    if (r < 0)
        return r;
    if (w.pid && rusage_va && copy_to_user(rusage_va, ru, RUSAGE_SIZE))
        return -EFAULT;
    if (nonblock && !w.pid && !(options & WNOHANG))
        return -EAGAIN;
    if (info_va) {
        int32_t si[32];
        memset(si, 0, sizeof si);
        if (w.pid) {
            si[0] = SIGCHLD;
            si[SI_CODE_AT] = w.code;
            int u = SI_FIELDS / 4;
            si[u] = w.pid;
            si[u + 1] = (int32_t)w.uid;
            si[u + 2] = w.code == CLD_EXITED ? (w.status >> 8) & 0xFF :
                    w.code == CLD_STOPPED || w.code == CLD_TRAPPED ? w.status >> 8 :   /* (a trace event above the signal) */
                    w.code == CLD_CONTINUED ? SIGCONT : w.status & 0x7F;
        }
        if (copy_to_user(info_va, si, sizeof si))
            return -EFAULT;
    }
    return 0;
}

/* ---- fork ---------------------------------------------------------- */

#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_PARENT         0x00008000
#define CLONE_VFORK          0x00004000
#define CLONE_THREAD         0x00010000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_CHILD_SETTID   0x01000000
#define CLONE_PIDFD          0x00001000
#define CLONE_CLEAR_SIGHAND  0x100000000ULL  /* (clone3 only) */
#define CLONE_SYSVSEM        0x00040000
/* namespaces: a kernel built without them refuses them, as this one does */
#define CLONE_NEWS           (0x00020000 | 0x02000000 | 0x04000000 | 0x08000000 | \
                              0x10000000 | 0x20000000 | 0x40000000 | 0x00000080)

/* fork, vfork and clone: a new process, or a new thread of this one */
long proc_fork(uint64_t flags, uint64_t child_stack, unsigned long ptid, unsigned long ctid, uint64_t tls,
               unsigned long pidfd)
{
#ifndef ARCH_TLS_ERROR
#define ARCH_TLS_ERROR EPERM            /* (as Linux's ARCH_SET_FS) */
#endif
    struct proc *p = current, *l = proc_leader(current);
    if ((flags & CLONE_SETTLS) && !arch_tls_ok(tls))
        return -ARCH_TLS_ERROR;
    int nr = ns_clone_check(flags);
    if (nr < 0)
        return nr;
    int cgr = cgroup_can_fork(p);       /* (a pids.max on the way: EAGAIN) */
    if (cgr < 0)
        return cgr;
    /* the result words checked before the child is made (it cannot be
       unmade); still written through put_user */
    if ((flags & CLONE_PIDFD) && ((flags & CLONE_THREAD) || !uvm_range_ok(p, pidfd, 4)))
        return (flags & CLONE_THREAD) ? -EINVAL : -EFAULT;
    if ((flags & CLONE_THREAD) && !(flags & CLONE_SIGHAND))
        return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM))
        return -EINVAL;
    if ((flags & CLONE_PARENT_SETTID) && !uvm_range_ok(p, ptid, 4))
        return -EFAULT;
    /* RLIMIT_NPROC: the processes and threads of the caller's real user, as
       Linux counts them; root and CAP_SYS_RESOURCE or CAP_SYS_ADMIN not
       held to it (ticket 0066: one user could fill the table) */
    if (p->rlim[6].cur != ~0ULL && p->uid != 0 && !capable(CAP_SYS_RESOURCE) && !capable(CAP_SYS_ADMIN)) {
        uint64_t mine = 0;
        for (int i = 0; i < proc_hi; i++)
            if (procs[i].state != P_UNUSED && procs[i].uid == p->uid)
                mine++;
        if (mine >= p->rlim[6].cur)
            return -EAGAIN;
    }
    if (threads_max < NPROC) {          /* (kernel.threads-max lowered: every one held to it) */
        int live = 0;
        for (int i = 0; i < proc_hi; i++)
            live += procs[i].state != P_UNUSED;
        if (live >= threads_max)
            return -EAGAIN;
    }
    struct proc *c = proc_alloc();
    if (!c)
        return -EAGAIN;
    if (flags & CLONE_VM) {
        c->mm = p->mm;
        c->mm->refs++;
    } else {
        c->mm = mm_new();
        if (!c->mm || uvm_copy(c, p) < 0) {
            if (c->mm)
                mm_put(c->mm);
            c->mm = 0;
            proc_free(c);
            return -ENOMEM;
        }
        c->mm->brk = p->mm->brk;
        c->mm->core_filter = p->mm->core_filter;
        memcpy(c->mm->auxv, p->mm->auxv, sizeof c->mm->auxv);
        c->mm->auxv_words = p->mm->auxv_words;
        c->mm->env_start = p->mm->env_start;
        c->mm->env_end = p->mm->env_end;
        c->mm->arg_start = p->mm->arg_start;
        c->mm->arg_end = p->mm->arg_end;
        c->mm->mmap_base = p->mm->mmap_base;
        c->mm->stack_top = p->mm->stack_top;
        mm_set_exe(c->mm, p->mm->exe, p->mm->exe_mnt);
    }
    if (flags & CLONE_FILES) {
        c->fdt = p->fdt;
        c->fdt->refs++;
    } else {
        c->fdt = fdt_copy(p->fdt);
    }
    if (flags & CLONE_SIGHAND) {
        c->sighand = p->sighand;
        c->sighand->refs++;
    } else {
        c->sighand = sighand_copy(p->sighand);
        if (c->sighand && (flags & CLONE_CLEAR_SIGHAND))   /* (as exec will: posix_spawn) */
            for (int s = 1; s <= NSIG; s++)
                if (c->sighand->act[s].handler != SIG_IGN)
                    memset(&c->sighand->act[s], 0, sizeof c->sighand->act[s]);
    }
    int whole = c->fdt && c->sighand && ns_fork(c, p, flags) >= 0 && pidns_assign(c) >= 0;
    if (whole) {
        if (flags & CLONE_THREAD)
            c->tgid = p->tgid;
        else
            c->parent = (flags & CLONE_PARENT) ? l->parent : l;
        whole = procfs_add(c) == 0;     /* (a thread's /proc/<tid>: there but not listed) */
    }
    if (!whole) {
        c->tgid = c->pid;
        c->parent = 0;
        uvm_switch(p->mm);
        mm_put(c->mm);
        proc_free(c);
        return -ENOMEM;
    }
    if (flags & CLONE_THREAD)
        c->parent = 0;                  /* threads are not waited for */
    c->cwd = p->cwd;
    c->root = p->root_lent ? p->real_root : p->root;
    if (flags & ns_flag(NS_MNT)) {      /* in the copy of the mounts */
        mount_ns_translate(&c->cwd);
        mount_ns_translate(&c->root);
    }
    c->umask = p->umask;
    if (flags & CLONE_FS)
        c->fs_group = p->fs_group;      /* (else its own, from its making) */
    c->uid = p->uid, c->euid = p->euid, c->suid = p->suid, c->fsuid = p->fsuid;
    c->gid = p->gid, c->egid = p->egid, c->sgid = p->sgid, c->fsgid = p->fsgid;
    c->ngroups = p->ngroups;
    groups_hold(p->groups);
    c->groups = p->groups;              /* (shared until either sets its own) */
    cred_fork(c, p);
    c->dumpable = p->dumpable;
    procfs_owner(c);                    /* (made above, before it had ids: its /proc is its own) */
    seccomp_fork(c, p);
    landlock_fork(c, p);
    keys_fork(c, p, (flags & CLONE_THREAD) != 0);
    cgroup_fork(c, p);
    c->pdeathsig = 0;
    c->execed = 0;
    c->exit_signal = (flags & CLONE_THREAD) ? 0 : (flags & CLONE_PARENT) ? l->exit_signal : (int)(flags & 0xFF);
    if (c->exit_signal > NSIG)
        c->exit_signal = 0;
    c->child_subreaper = 0;
    c->no_new_privs = p->no_new_privs;
    ns_fork_caps(c, flags);             /* (after the copies: in a sandbox user namespace no_new_privs,
                                           a new one's full sets; 0209) */
    c->dumpable = p->dumpable;
    c->timerslack = c->timerslack_def = p->timerslack;
    c->oom_score_adj = proc_leader(p)->oom_score_adj;
    c->oom_score_adj_min = proc_leader(p)->oom_score_adj_min;
    c->mpol = p->mpol;
    if ((flags & (CLONE_VM | CLONE_VFORK)) != CLONE_VM) {   /* a new thread starts without one */
        c->ss_sp = p->ss_sp;
        c->ss_size = p->ss_size;
        c->ss_flags = p->ss_flags;
    }
    c->mpol_nodes = p->mpol_nodes;
    c->thp_disable = p->thp_disable;
    memcpy(c->rlim, p->rlim, sizeof c->rlim);
    c->nice = p->nice;
    c->cpus_allowed = p->cpus_allowed;
    c->cpus_user = p->cpus_user;
    cgroup_cpus_apply(c);               /* (CLONE_INTO_CGROUP: another cpuset's) */
    c->ioprio = p->ioprio;
    c->policy = p->policy & 0xFF;
    c->rt_prio = p->rt_prio;
    if (p->policy & 0x40000000) {       /* SCHED_RESET_ON_FORK */
        c->policy = 0;
        c->rt_prio = 0;
        if (c->nice < 0)
            c->nice = 0;
    }
    c->personality = p->personality;
    c->ctty = l->ctty;
    c->pgid = p->pgid;
    c->sid = p->sid;
    memcpy(c->name, p->name, sizeof c->name);
    memcpy(c->cmdline, p->cmdline, sizeof c->cmdline);
    c->cmdline_len = p->cmdline_len;
    memcpy(c->exe, p->exe, sizeof c->exe);
    c->sig_blocked = p->sig_blocked;

    *c->tf = *p->tf;
    arch_thread_fork(c, p, (flags & CLONE_SETTLS) != 0, tls);   /* (the TLS may be a register of the frame) */
    tf_set_ret(c->tf, 0);
    if (child_stack)
        tf_set_sp(c->tf, child_stack);
    int32_t ptidv = pid_vnr(c->pid), ctidv = pid_nr_ns(c->pid, pidns_active(c));
    if (flags & CLONE_PARENT_SETTID)
        put_user(ptidv, ptid);
    if ((flags & CLONE_CHILD_SETTID) && (flags & CLONE_VM))
        put_user(ctidv, ctid);          /* (shared memory: at once, as well) */
    if (flags & CLONE_CHILD_SETTID)
        c->set_child_tid = ctid;
    if (flags & CLONE_CHILD_CLEARTID)
        c->clear_child_tid = ctid;
    int pid = c->pid;
    tf_no_step(c->tf);                  /* a parent's single step is not the child's */
    int event = ptrace_fork(p, c, flags);
    int vpid = pid_vnr(pid);            /* the child's pid as the parent sees it */
    if (flags & CLONE_PIDFD) {
        long fd = pidfd_create(pid, 0);
        int32_t v = fd < 0 ? -1 : (int32_t)fd;
        put_user(v, pidfd);             /* (the child runs regardless) */
    }
    if (flags & CLONE_VFORK) {
        c->vfork_parent = p;
        p->vfork_done = 0;
    }
    proc_runnable(c);
    if (event)
        ptrace_event(event, (uint64_t)vpid);
    if (flags & CLONE_VFORK) {
        /* the parent waits until the child has exec'd or exited */
        while (!p->vfork_done)
            if (sleep_on(&p->vfork_done) < 0) {
                /* a signal: the parent goes on (it may exit); the child,
                   if still there, must not point at it (ticket 0023) */
                struct proc *k = proc_find(pid);
                if (k && k->vfork_parent == p)
                    k->vfork_parent = 0;
                break;
            }
        if (event)
            ptrace_event(5, (uint64_t)vpid);    /* PTRACE_EVENT_VFORK_DONE */
    }
    return vpid;
}

static int place_is(struct path p, struct mount *m, struct inode *ip)
{
    return m ? p.mnt == m : p.ip == ip;
}

/* Is some process's working directory or root on mount m (m 0: is it the
   directory ip), or has a call under way walked there? They point there
   without holding it (kernel/fs/file.c: inode_reclaim; fs/mount.c). */
int procs_at(struct mount *m, struct inode *ip)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED)
            continue;
        if (place_is(p->cwd, m, ip) || place_is(p->root, m, ip) ||
            (p->root_lent && place_is(p->real_root, m, ip)))
            return 1;
        for (int k = 0; k < p->nwalked && k < WALKED; k++)
            if (place_is(p->walked[k], m, ip)) {
                p->walk_dead = 1;       /* (looked at again as its call ends) */
                return 1;
            }
    }
    return 0;
}

/* the working directory, root and umask: shared by those with one fs_group */
void fs_set_cwd(struct path d)
{
    for (int i = 0; i < proc_hi; i++)
        if (live(&procs[i]) && procs[i].fs_group == current->fs_group)
            procs[i].cwd = d;
    fs_sweep();
}

void fs_set_root(struct path d)
{
    for (int i = 0; i < proc_hi; i++)
        if (live(&procs[i]) && procs[i].fs_group == current->fs_group)
            *(procs[i].root_lent ? &procs[i].real_root : &procs[i].root) = d;
    fs_sweep();
}

void fs_set_umask(uint32_t m)
{
    for (int i = 0; i < proc_hi; i++)
        if (live(&procs[i]) && procs[i].fs_group == current->fs_group)
            procs[i].umask = m;
}

int fs_is_shared(struct proc *p)
{
    for (int i = 0; i < proc_hi; i++)
        if (&procs[i] != p && live(&procs[i]) && procs[i].fs_group == p->fs_group)
            return 1;
    return 0;
}

/* unshare: what is shared with other processes or threads becomes this
   one's own. Descriptors are copied, the working directory, root and
   umask change alone from here on; the rest is never shared here, or is
   shared only by threads (and then cannot be unshared). */
long proc_unshare(uint64_t flags)
{
    struct proc *p = current;
    int nr = ns_clone_check(flags & ~(uint64_t)CLONE_FS);   /* (with CLONE_NEWNS: not shared here, so no conflict) */
    if (nr < 0)
        return nr;
    if (flags & ~(uint64_t)(CLONE_FILES | CLONE_FS | CLONE_SYSVSEM | CLONE_VM | CLONE_SIGHAND |
                            CLONE_THREAD | CLONE_NEWS))
        return -EINVAL;
    if (flags & (CLONE_VM | CLONE_SIGHAND | CLONE_THREAD)) {
        int threads = 0;
        for (int i = 0; i < proc_hi; i++)
            if (procs[i].tgid == p->tgid && live(&procs[i]))
                threads++;
        if (threads > 1 || ((flags & CLONE_VM) && p->mm->refs > 1) ||
            ((flags & CLONE_SIGHAND) && p->sighand->refs > 1))
            return -EINVAL;
    }
    if ((flags & CLONE_FILES) && p->fdt->refs > 1 && fdt_over(p->fdt))
        return -EMFILE;
    if ((nr = ns_unshare(flags)) < 0)
        return nr;
    if (flags & (CLONE_FS | ns_flag(NS_MNT) | ns_flag(NS_USER)))
        p->fs_group = ++fs_groups;      /* (a new mount or user namespace: implied, as Linux) */
    if ((flags & CLONE_FILES) && p->fdt->refs > 1) {
        struct fdtable *t = fdt_copy(p->fdt);
        if (!t)
            return -ENOMEM;
        fdt_put(p->fdt);
        p->fdt = t;
    }
    return 0;
}

/* ---- execve -------------------------------------------------------- */

#define ARG_MAX   (256 * 1024)
#define ARGV_MAX  4096

/* Copy a user string vector into one kernel block: the pointers, then the
   strings. *out is NULL-terminated; free it with kfree. Each of the
   program's pointers is read once and each string copied once (a copy
   that did not fit is made again into a bigger buffer, and that one is
   used): another thread changing them meanwhile changes nothing here
   (tickets 0020, 0024). */
static int copy_strv(unsigned long uv, char ***out, size_t *budget)
{
    size_t n = 0, bytes = 0, cap = 0;
    char *buf = 0;
    int r = 0;
    if (uv) {
        for (;; n++) {
            if (n >= ARGV_MAX) {
                r = -E2BIG;
                goto fail;
            }
            uint8_t w[8];
            if (copy_from_user(w, uv + n * UWORD, UWORD)) {
                r = -EFAULT;
                goto fail;
            }
            uint64_t s = get_word(w);   /* (the program's pointers) */
            if (!s)
                break;
            for (;;) {
                long len = cap > bytes ? strncpy_from_user(buf + bytes, s, cap - bytes) : -ENAMETOOLONG;
                if (len >= 0) {
                    bytes += (size_t)len + 1;
                    break;
                }
                if (len != -ENAMETOOLONG) {
                    r = len;
                    goto fail;
                }
                if (cap >= *budget) {   /* (the strings are too much) */
                    r = -E2BIG;
                    goto fail;
                }
                size_t ncap = cap ? cap * 2 : 4096;
                if (ncap > *budget)
                    ncap = *budget;
                char *nb = krealloc(buf, ncap);
                if (!nb) {
                    r = -ENOMEM;
                    goto fail;
                }
                buf = nb;
                cap = ncap;
            }
        }
    }
    *budget -= bytes;
    char **v = kmalloc((n + 1) * sizeof(char *) + bytes);
    if (!v) {
        r = -ENOMEM;
        goto fail;
    }
    char *dst = (char *)(v + n + 1);
    if (bytes)
        memcpy(dst, buf, bytes);
    for (size_t i = 0; i < n; i++) {
        v[i] = dst;
        dst += strlen(dst) + 1;
    }
    v[n] = 0;
    *out = v;
fail:
    kfree(buf);
    return r;
}

/* "#!interp [arg]" in the first line: the interpreter and its argument */
static int shebang(struct inode *ip, char *buf, size_t bufsz, char **interp, char **arg)
{
    long n = fs_read(ip, 0, buf, bufsz - 1);
    const char *pe = rulsw_pe_interp(buf, n);
    if (pe) {                           /* a PE: its loader runs it (RULSW, 0083) */
        *interp = (char *)pe;
        *arg = 0;
        return 1;
    }
    if (n < 2 || buf[0] != '#' || buf[1] != '!')
        return 0;
    buf[n] = 0;
    char *s = buf + 2, *e = s;
    while (*e && *e != '\n')
        e++;
    *e = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!*s)
        return -ENOEXEC;
    *interp = s;
    while (*s && *s != ' ' && *s != '\t')
        s++;
    *arg = 0;
    if (*s) {
        *s++ = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s) {
            *arg = s;
            char *t = s + strlen(s);    /* trailing blanks */
            while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r'))
                *--t = 0;
        }
    }
    return 1;
}

/* a program: a regular file, executable by the caller, on a mount that
   lets programs run (not noexec); *m the mount it was found through */
static int exec_ok(struct inode *ip, struct mount *m)
{
    if ((ip->mode & S_IFMT) != S_IFREG)
        return -EACCES;
    int r = may(ip, 1);
    if (r < 0)
        return r;
    if (mount_flags(m) & MNT_NOEXEC)
        return -EACCES;
    return landlock_path((struct path){ m, ip }, LL_EXECUTE);
}

int find_exec(struct path cwd, const char *path, struct inode **ip, struct mount **m)
{
    struct path p;
    int r = fs_lookup_path(cwd, path, &p);
    if (r < 0)
        return r;
    *ip = p.ip;
    *m = p.mnt;
    return exec_ok(p.ip, p.mnt);
}

/* Replace p's program with path (kernel strings), found from dir, or with
   the inode given. On failure p is unchanged. */
static long do_exec(struct proc *p, struct path dir, struct inode *given, const char *path,
                    char *const argv[], char *const envp[])
{
    char **xargv = 0;
    char *sb = 0;
    long r;
    struct inode *ip = given;
    struct mount *xm = 0;
    if (given) {
        xm = dir.ip == given && dir.mnt ? dir.mnt : mount_find(given);
        if ((r = exec_ok(ip, xm)) < 0)
            goto out;
    } else if ((r = find_exec(dir, path, &ip, &xm)) < 0) {
        goto out;
    }
    sb = kmalloc(256);
    char *interp, *iarg;
    if (!sb) {
        r = -ENOMEM;
        goto out;
    }
    r = shebang(ip, sb, 256, &interp, &iarg);
    if (r < 0)
        goto out;
    char *const *run_argv = argv;
    if (r == 1) {
        size_t argc = 0;
        while (argv[argc])
            argc++;
        xargv = kmalloc((argc + 4) * sizeof(char *));
        if (!xargv) {
            r = -ENOMEM;
            goto out;
        }
        size_t k = 0;
        xargv[k++] = interp;
        if (iarg)
            xargv[k++] = iarg;
        xargv[k++] = (char *)path;
        for (size_t i = 1; i < argc; i++)
            xargv[k++] = argv[i];
        xargv[k] = 0;
        run_argv = xargv;
        if ((r = find_exec(p->cwd, interp, &ip, &xm)) < 0)
            goto out;
    }

    if (ip->writers > 0) {              /* open for writing somewhere */
        r = -ETXTBSY;
        goto out;
    }
    /* on a nosuid mount, set-id bits and file capabilities count for nothing */
    int nosuid = (mount_flags(xm) & MNT_NOSUID) != 0;
    if ((r = cred_exec_check(p, ip, nosuid)) < 0)
        goto out;
    /* a set-id program's layout is not the caller's to fix: the
       personality flags that would (ADDR_NO_RANDOMIZE...) go, before the
       image is laid out (Linux's PER_CLEAR_ON_SETID); back if it fails */
    uint32_t old_pers = p->personality;
    if (cred_exec_gains(p, ip, nosuid)) {
        p->personality &= ~PER_CLEAR_ON_SETID;
        /* until the ids are the new ones, no ptrace, /proc/<pid>/mem or
           process_vm_* reaches it: its new image is in place, and the
           loader, the old image's end and the close-on-exec closes may
           sleep, before cred_exec (Linux's cred_guard_mutex; the second
           audit's C2) */
        p->exec_gains = EXEC_GAINS;
    }
    if (may(ip, 4) < 0)
        p->exec_gains |= EXEC_UNREAD;   /* (nor one its user may run and not read; elf_exec: its dynamic linker) */
    /* build the new image in a fresh address space; keep the old one until
       it has worked */
    struct mm *old = p->mm;
    p->mm = mm_new();
    uint64_t entry, user_rsp;
    r = p->mm ? elf_exec(p, ip, path, run_argv, envp, &entry, &user_rsp) : -ENOMEM;
    if (r < 0) {
        struct mm *nm = p->mm;          /* (the loader left its tables loaded: off them first) */
        p->mm = old;
        uvm_switch(old);
        mm_put(nm);
        p->personality = old_pers;
        p->exec_gains = 0;
        goto out;
    }
    mm_set_exe(p->mm, ip, xm);
    p->mm->core_filter = old ? old->core_filter : 0;
    if (old) {                          /* the old image's robust futexes and joiners, as at exit */
        struct mm *nm = p->mm;
        p->mm = old;
        uvm_switch(old);                /* (its memory, not the new image's the loader left loaded) */
        robust_exit(p);
        int32_t zero = 0;
        if (p->clear_child_tid && old->refs > 1 && put_user(zero, p->clear_child_tid) == 0)
            futex_wake(p, p->clear_child_tid, 1);
        p->clear_child_tid = 0;
        p->mm = nm;
    }
    uvm_switch(p->mm);
    if (old) {
        /* the other threads go; their process is now this image */
        for (int i = 0; i < proc_hi; i++) {
            struct proc *q = &procs[i];
            if (q != p && q->tgid == p->tgid && live(q)) {
                q->tgid = q->pid;
                q->parent = 0;
                signal_send(q, SIGKILL);
            }
        }
        mm_put(old);
    }
    vfork_release(p);
    if (p->fdt->refs > 1) {
        struct fdtable *t = fdt_copy(p->fdt);
        if (t) {
            fdt_put(p->fdt);
            p->fdt = t;
        }
    }
    if (p->sighand->refs > 1) {
        struct sighand *h = sighand_copy(p->sighand);
        if (h) {
            sighand_put(p->sighand);
            p->sighand = h;
        }
    }

    for (int i = 0; i < p->fdt->max; i++)
        if (p->fdt->files[i] && p->fdt->cloexec[i]) {
            struct file *f = p->fdt->files[i];
            fdtab_clear(p->fdt, i);
            file_close(f);
        }
    for (int s = 1; s <= NSIG; s++)
        if (p->sighand->act[s].handler != SIG_IGN)
            memset(&p->sighand->act[s], 0, sizeof p->sighand->act[s]);
    ptimer_drop(p->tgid);
    rulsw_exec(p);                      /* (an NT process exec'ing: a Linux one again) */
    p->exit_signal = SIGCHLD;
    int secure = cred_exec(p, ip, nosuid);
    if (p->exec_gains & EXEC_UNREAD)
        p->dumpable = 0;                /* (Linux's would_dump) */
    elf_auxv_creds(p, secure);
    keys_exec(p);   /* set-user-id and set-group-id programs */
    p->exec_gains = 0;                  /* (its ids, and dumpable, are the new ones now) */
    p->ss_sp = p->ss_size = 0;          /* no alternate signal stack */
    p->ss_flags = 0;
    set_name(p, path);
    {
        size_t k = 0;
        for (size_t i = 0; run_argv[i] && k < sizeof p->cmdline; i++) {
            size_t len = strlen(run_argv[i]) + 1;
            if (k + len > sizeof p->cmdline)
                len = sizeof p->cmdline - k;
            memcpy(p->cmdline + k, run_argv[i], len);
            k += len;
        }
        p->cmdline_len = (int)k;
    }
    /* /proc/<pid>/exe: the program loaded (a script's interpreter), by the
       name it has; else the path as given, made absolute */
    if (fs_name(0, ip, p->exe, sizeof p->exe) < 0) {
        size_t plen = strlen(path);
        if (path[0] == '/' || fs_path(dir, p->exe, sizeof p->exe) < 0) {
            p->exe[0] = 0;
        } else if (strlen(p->exe) > 1) {
            size_t e = strlen(p->exe);
            if (e + 1 < sizeof p->exe)
                p->exe[e++] = '/', p->exe[e] = 0;
        } else {
            p->exe[0] = '/';
            p->exe[1] = 0;
        }
        size_t e = strlen(p->exe);
        if (e + plen < sizeof p->exe)
            memcpy(p->exe + e, path, plen + 1);
    }
    arch_thread_exec(p);
    start_user(p, entry, user_rsp);
    r = 0;
    if (p->tracer) {
        arch_thread_sync(p);            /* the tracer reads the new image's state */
        ptrace_exec(p->pid);
    }
out:
    kfree(sb);
    kfree(xargv);
    return r;
}

long proc_execve(const char *upath, char *const uargv[], char *const uenvp[])
{
    struct proc *p = current;
    char *path = kmalloc(4096);
    char **argv = 0, **envp = 0;
    long r;
    size_t budget = ARG_MAX;
    if (!path)
        return -ENOMEM;
    if (uvm_strncpy(p, path, (uint64_t)(unsigned long)upath, 4096) < 0) {
        kfree(path);                    /* (copied once: ticket 0020) */
        return -EFAULT;
    }
    if ((r = copy_strv((uint64_t)(unsigned long)uargv, &argv, &budget)) == 0 &&
        (r = copy_strv((uint64_t)(unsigned long)uenvp, &envp, &budget)) == 0)
        r = do_exec(p, p->cwd, 0, path, argv, envp);
    kfree(argv);
    kfree(envp);
    kfree(path);
    return r;
}

long proc_execveat(struct path dir, struct inode *ip, const char *kpath, char *const uargv[],
                   char *const uenvp[])
{
    struct proc *p = current;
    char *path = kstrdup(kpath);
    char **argv = 0, **envp = 0;
    long r;
    size_t budget = ARG_MAX;
    if (!path)
        return -ENOMEM;
    if ((r = copy_strv((uint64_t)(unsigned long)uargv, &argv, &budget)) == 0 &&
        (r = copy_strv((uint64_t)(unsigned long)uenvp, &envp, &budget)) == 0)
        r = do_exec(p, dir, ip, path, argv, envp);
    kfree(argv);
    kfree(envp);
    kfree(path);
    return r;
}

/* ---- kernel threads (ticket 0068: the Wi-Fi library's tasks) ----
   A thread of the kernel's own: its first switch lands in user_return as
   a new process's does, which runs fn(arg) instead of leaving for user
   mode. It runs as kernel code does (the big lock held, interrupts
   masked) and blocks by sleep_nointr. Root's credentials; no memory, no
   files; no signal table, so no signal reaches it. */
struct proc *kthread_create(void (*fn)(void *), void *arg, const char *name, int rt_prio)
{
    if (!initproc)
        return 0;                       /* (pid 1 is init's) */
    struct proc *p = proc_alloc();
    if (!p)
        return 0;
    cred_init(p);
    p->kfn = fn;
    p->karg = arg;
    p->pgid = p->sid = initproc->pid;
    ksnprintf(p->name, sizeof p->name, "%s", name);
    if (rt_prio > 0) {
        p->policy = 1;                  /* SCHED_FIFO */
        p->rt_prio = rt_prio > 99 ? 99 : rt_prio;
    }
    proc_runnable(p);
    return p;
}

/* ---- kernel.hotplug: a program run at each of the kernel's uevents
   (Linux's uevent_helper; mdev's old way, Alpine's init.d/mdev; 0190) ----
   A process of init's: its child, root's credentials, the first
   namespaces, init's root, cwd /, the console for 0-2. Its argv the
   helper and the event's SUBSYSTEM; its environment the event's KEY=VALUE
   pairs (ACTION, DEVPATH, SUBSYSTEM, SEQNUM, ...), HOME and PATH. Made as
   a kernel thread whose first run (user_return) execs the helper in its
   own context, so the exec may sleep; then it leaves for user mode. Only
   the kernel's own events (a user-space uevent never runs it: socket.c's
   uevent_send goes to netlink alone). At most HP_MAX at once. */
char hotplug_path[256];
#define HP_MAX 64

struct hp_ev {
    size_t len;
    char path[256];
    char buf[];
};

static void hotplug_run(void *arg)
{
    struct proc *p = current;
    struct hp_ev *e = arg;
    char *argv[3] = { e->path, 0, 0 };
    char *envp[40];
    int ne = 0;
    envp[ne++] = "HOME=/";
    envp[ne++] = "PATH=/sbin:/bin:/usr/sbin:/usr/bin";
    for (size_t i = 0; i < e->len && ne < 39;) {    /* "ACTION@DEVPATH\0KEY=VALUE\0..." */
        char *s = e->buf + i;
        size_t k = 0;
        int eq = 0;
        while (i + k < e->len && s[k]) {
            eq |= s[k] == '=';
            k++;
        }
        if (i && eq) {
            envp[ne++] = s;
            if (!strncmp(s, "SUBSYSTEM=", 10))
                argv[1] = s + 10;
        }
        i += k + 1;
    }
    envp[ne] = 0;
    p->fdt = fdt_copy(0);
    p->sighand = sighand_copy(0);
    long r = -ENOMEM;
    if (p->fdt && p->sighand) {
        p->fdt->files[0] = file_console();
        p->fdt->files[1] = file_console();
        p->fdt->files[2] = file_console();
        p->cwd = fs_root_path();
        r = do_exec(p, p->cwd, 0, e->path, argv, envp);
    }
    if (r < 0 && kprintf_ratelimit())
        kprintf("rainyday: hotplug: %s: cannot execute (error %ld)\n", e->path, -r);
    kfree(e);
    if (r < 0)
        proc_exit(127);
}

void hotplug_event(const char *ev, size_t len)
{
    if (!hotplug_path[0] || !initproc || len > 8192)
        return;
    int live = 0;
    for (int i = 0; i < proc_hi; i++)
        live += procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE && procs[i].hotplug;
    if (live >= HP_MAX) {
        if (kprintf_ratelimit())
            kprintf("rainyday: hotplug: %d helpers still running: an event's not run\n", live);
        return;
    }
    struct hp_ev *e = kmalloc(sizeof *e + len + 1);
    struct proc *p = e ? proc_alloc() : 0;
    if (!p) {
        kfree(e);
        return;
    }
    e->len = len;
    memcpy(e->path, hotplug_path, sizeof e->path);
    memcpy(e->buf, ev, len);
    e->buf[len] = 0;
    cred_init(p);
    p->dumpable = 1;
    p->timerslack = p->timerslack_def = 50000;
    p->exit_signal = SIGCHLD;
    p->parent = initproc;               /* (init reaps it: SIGCHLD at its exit) */
    p->pgid = p->sid = p->pid;
    p->hotplug = 1;
    p->kfn = hotplug_run;
    p->karg = e;
    p->kuser = 1;
    ksnprintf(p->name, sizeof p->name, "hotplug");
    procfs_add(p);
    proc_runnable(p);
}

static int kthread_gone;

void kthread_exit(void)
{
    for (;;)
        sleep_nointr(&kthread_gone);    /* (never woken: the slot stays, a leak of one per ended thread) */
}

/* ---- a program the kernel runs with a file as its standard input
   (core_pattern's: coredump.c), as the hotplug helper is: root's
   credentials, the first namespaces, init's child. As Linux's: no other
   descriptor, an empty environment ---- */
struct helper {
    struct file *in;
    int pidfd;                          /* a process's id: descriptor 3 names it; 0: none */
    char *argv[HELPER_ARGS + 1];
    char text[];
};

static void helper_run(void *arg)
{
    struct proc *p = current;
    struct helper *h = arg;
    char *envp[1] = { 0 };
    long r = -ENOMEM;
    p->fdt = fdt_copy(0);
    p->sighand = sighand_copy(0);
    if (p->fdt)
        p->fdt->files[0] = h->in;
    else
        file_close(h->in);
    if (p->fdt && h->pidfd && fdtab_grow(p->fdt, 3) == 0) {
        long fd = pidfd_create(h->pidfd, 0);
        if (fd >= 0) {
            struct file *f = p->fdt->files[fd];
            fdtab_clear(p->fdt, (int)fd);
            p->fdt->files[3] = f;       /* (kept through the exec) */
        }
    }
    if (p->fdt && p->sighand) {
        p->cwd = fs_root_path();
        r = do_exec(p, p->cwd, 0, h->argv[0], h->argv, envp);
    }
    if (r < 0 && kprintf_ratelimit())
        kprintf("rainyday: %s: cannot execute (error %ld)\n", h->argv[0], -r);
    kfree(h);
    if (r < 0)
        proc_exit(127);
}

/* argv is copied; in is taken if it returns 0 */
int user_helper(char *const argv[], struct file *in, int pidfd)
{
    size_t len = 0;
    int n = 0;
    for (; argv[n]; n++)
        len += strlen(argv[n]) + 1;
    if (!n || n > HELPER_ARGS || !initproc)
        return -EINVAL;
    struct helper *h = kzalloc(sizeof *h + len);
    struct proc *p = h ? proc_alloc() : 0;
    if (!p) {
        kfree(h);
        return -ENOMEM;
    }
    char *t = h->text;
    for (int i = 0; i < n; i++) {
        size_t k = strlen(argv[i]) + 1;
        memcpy(t, argv[i], k);
        h->argv[i] = t;
        t += k;
    }
    h->in = in;
    h->pidfd = pidfd;
    cred_init(p);
    p->dumpable = 1;
    p->timerslack = p->timerslack_def = 50000;
    p->exit_signal = SIGCHLD;
    p->parent = initproc;
    p->pgid = p->sid = p->pid;
    p->rlim[4].cur = 1;                 /* (it leaves no core of its own to a program: Linux's mark) */
    p->kfn = helper_run;
    p->karg = h;
    p->kuser = 1;
    ksnprintf(p->name, sizeof p->name, "helper");
    procfs_add(p);
    proc_runnable(p);
    return 0;
}

static void kthread_main(struct proc *p)
{
    p->kfn(p->karg);
    kthread_exit();
}

void proc_start_init(const char *path, char *const argv[], const char *cwd)
{
    struct proc *p = proc_alloc();
    if (!p)
        panic("init: out of memory");
    initproc = p;
    cred_init(p);
    p->dumpable = 1;
    p->timerslack = p->timerslack_def = 50000;
    p->pgid = p->sid = p->pid;
    p->fdt = fdt_copy(0);
    p->sighand = sighand_copy(0);
    if (!p->fdt || !p->sighand)
        panic("init: out of memory");
    procfs_add(p);
    p->cwd = fs_root_path();
    if (cwd && fs_lookup_path(fs_root_path(), cwd, &p->cwd) < 0)
        panic("init: no such working directory");
    p->fdt->files[0] = file_console();
    p->fdt->files[1] = file_console();
    p->fdt->files[2] = file_console();
    /* (no controlling terminal, as on Linux: /dev/console never becomes
       one by being opened; a session takes the console by opening
       /dev/ttyS0 or /dev/tty1, or by TIOCSCTTY) */
    current = p;                        /* do_exec works on the current process */
    long r = do_exec(p, p->cwd, 0, path, argv, init_envp);
    current = 0;
    if (r < 0) {
        kprintf("rainyday: init: %s: cannot execute (error %ld)\n", path, -r);
        panic("no init program");
    }
    proc_runnable(p);
    boot_stack_check();                 /* (main.c: the boot's deepest point is behind us) */
    kprintf("rainyday: starting %s (pid 1)\n", path);
}


