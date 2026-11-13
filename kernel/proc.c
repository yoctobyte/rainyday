/* Gibux: processes and the scheduler.
 *
 * One CPU. The kernel runs with interrupts off; they are on in user mode and
 * while the scheduler waits for work. A process gives up the CPU in sched():
 * it switches (swtch) to the scheduler's stack, and the scheduler switches to
 * the next runnable process. The timer preempts a process running in user
 * mode (user_return calls yield).
 */
#include "proc.h"
#include "cred.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
extern const char *trace_name;     /* syscall.c */
#include "panic.h"
#include "lib/string.h"
#include "tty.h"
#include "net/net.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/layout.h"
#include "arch/x86_64/x86.h"

struct proc procs[NPROC];
struct proc *current;
volatile uint64_t ticks;
static struct proc *initproc;
static uint64_t scheduler_ctx;
static int next_pid = 1;
static int need_resched;
uint8_t fx_clean[512] __attribute__((aligned(16)));

#define KBLOCK (KSTACK_SIZE + 512 + 16)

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

static struct proc *proc_alloc(void)
{
    struct proc *p = 0;
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state == P_UNUSED) {
            p = &procs[i];
            break;
        }
    if (!p)
        return 0;
    memset(p, 0, sizeof *p);
    p->kstack = kmalloc(KBLOCK);
    if (!p->kstack)
        return 0;
    p->fx = (uint8_t *)(((uint64_t)p->kstack + 15) & ~15UL);
    memcpy(p->fx, fx_clean, 512);
    p->kstack_top = ((uint64_t)p->kstack + KBLOCK) & ~15UL;
    p->tf = (struct trapframe *)(p->kstack_top - sizeof(struct trapframe));
    /* the first switch to p "returns" into fork_trampoline, which leaves
       the kernel through p->tf; six zeros for swtch's callee-saved pops */
    uint64_t *sp = (uint64_t *)p->tf;
    *--sp = (uint64_t)fork_trampoline;
    for (int i = 0; i < 6; i++)
        *--sp = 0;
    p->ctx = (uint64_t)sp;
    p->pid = next_pid++;
    p->umask = 022;
    /* Linux's defaults: what fork does not copy over, init starts with */
    for (int r = 0; r < NRLIMIT; r++)
        p->rlim[r].cur = p->rlim[r].max = ~0UL;     /* RLIM_INFINITY */
    p->rlim[3].cur = 8 << 20;                       /* RLIMIT_STACK: 8 MiB */
    p->rlim[4].cur = 0;                             /* RLIMIT_CORE */
    p->rlim[7].cur = 1024;                          /* RLIMIT_NOFILE */
    p->rlim[7].max = NFILE;
    p->rlim[8].cur = p->rlim[8].max = 8 << 20;      /* RLIMIT_MEMLOCK */
    p->rlim[12].cur = p->rlim[12].max = 819200;     /* RLIMIT_MSGQUEUE */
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
    m->pml4 = vm_create();
    if (!m->pml4) {
        kfree(m);
        return 0;
    }
    return m;
}

/* the caller is not running on m's page tables */
static void mm_put(struct mm *m)
{
    if (!m || --m->refs > 0)
        return;
    vm_destroy(m->pml4);
    uvm_free_list(m->vmas);
    kfree(m);
}

static struct fdtable *fdt_copy(struct fdtable *src)
{
    struct fdtable *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    t->refs = 1;
    if (src)
        for (int i = 0; i < NFILE; i++)
            if (src->files[i]) {
                t->files[i] = file_dup(src->files[i]);
                t->cloexec[i] = src->cloexec[i];
            }
    return t;
}

static void fdt_put(struct fdtable *t)
{
    if (!t || --t->refs > 0)
        return;
    for (int i = 0; i < NFILE; i++)
        if (t->files[i])
            file_close(t->files[i]);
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
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].pid == p->tgid)
            return &procs[i];
    return p;
}

static int live(struct proc *q)
{
    return q->state != P_UNUSED && q->state != P_EMBRYO && q->state != P_ZOMBIE;
}

/* threads of process tgid still running, other than except */
static int group_alive(int tgid, struct proc *except)
{
    int n = 0;
    for (int i = 0; i < NPROC; i++)
        if (&procs[i] != except && procs[i].tgid == tgid && live(&procs[i]))
            n++;
    return n;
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
    procfs_remove(p->pid);
    fdt_put(p->fdt);
    p->fdt = 0;
    sighand_put(p->sighand);
    p->sighand = 0;
    kfree(p->kstack);
    p->kstack = 0;
    p->state = P_UNUSED;
}

struct proc *proc_find(int pid)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].state != P_EMBRYO && procs[i].pid == pid)
            return &procs[i];
    return 0;
}

/* ---- scheduling ---------------------------------------------------- */

void scheduler(void)
{
    int last = 0;
    current = 0;
    for (;;) {
        /* real time first: of the runnable FIFO and RR threads, the
           highest priority, round robin among equals */
        struct proc *p = 0, *first = 0;
        int first_at = 0, best = 0;
        for (int i = 1; i <= NPROC; i++) {
            struct proc *q = &procs[(last + i) % NPROC];
            if (q->state == P_RUNNABLE && q->rt_prio > best) {
                best = q->rt_prio;
                p = q;
                first_at = (last + i) % NPROC;
            }
        }
        if (p)
            last = first_at;
        /* round robin; a process with a positive nice passes up to
           nice / 5 turns (nice 19: it runs one turn in five) while
           another can run */
        for (int i = 1; !p && i <= NPROC; i++) {
            struct proc *q = &procs[(last + i) % NPROC];
            if (q->state != P_RUNNABLE)
                continue;
            if (!first) {
                first = q;
                first_at = (last + i) % NPROC;
            }
            if (q->nice > 0 && q->sched_skip < q->nice / 5 + 1) {
                q->sched_skip++;
                continue;
            }
            q->sched_skip = 0;
            p = q;
            last = (last + i) % NPROC;
            break;
        }
        if (!p && first) {
            p = first;
            last = first_at;
        }
        if (!p) {
            irq_enable_and_halt();
            continue;
        }
        p->state = P_RUNNING;
        current = p;
        need_resched = 0;
        p->slice_left = p->nice < 0 ? 1 + (-p->nice) / 4 : 1;    /* -20: 6 ticks */
        if (p->rt_prio)                 /* FIFO: until it blocks; RR: 100 ms */
            p->slice_left = (p->policy & 0xFF) == 1 ? 0x7FFFFFFF : HZ / 10;
        vm_switch(p->mm->pml4);
        cpu_set_kernel_stack(p->kstack_top);
        fxrstor(p->fx);
        wrmsr(MSR_FS_BASE, p->fs_base);
        wrmsr(MSR_GS_BASE, p->gs_base);
        swtch(&scheduler_ctx, p->ctx);
        current = 0;
        if (p->state == P_ZOMBIE && p->reap_self)
            proc_free(p);               /* off its stack now */
    }
}

void sched(void)
{
    struct proc *p = current;
    fxsave(p->fx);
    p->fs_base = rdmsr(MSR_FS_BASE);
    p->gs_base = rdmsr(MSR_GS_BASE);
    swtch(&p->ctx, scheduler_ctx);
}

void yield(void)
{
    current->state = P_RUNNABLE;
    sched();
}

int sleep_until(void *chan, uint64_t tick)
{
    struct proc *p = current;
    if (signal_pending(p))
        return -EINTR;
    p->chan = chan;
    p->wake_tick = tick;
    p->state = P_SLEEPING;
    sched();
    p->chan = 0;
    p->wake_tick = 0;
    return signal_pending(p) ? -EINTR : 0;
}

/* a sleep signals do not end (the caller loops on its condition) */
void sleep_nointr(void *chan)
{
    struct proc *p = current;
    p->chan = chan;
    p->state = P_SLEEPING;
    sched();
    p->chan = 0;
}

int sleep_on(void *chan)
{
    return sleep_until(chan, 0);
}

void wakeup(void *chan)
{
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state == P_SLEEPING && procs[i].chan == chan)
            procs[i].state = P_RUNNABLE;
}

void timer_tick(int from_user)
{
    ticks++;
    if (current) {
        if (from_user)
            current->utime++;
        else
            current->stime++;
    }
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_SLEEPING && p->wake_tick && ticks >= p->wake_tick)
            p->state = P_RUNNABLE;
        if (p->alarm_tick && ticks >= p->alarm_tick) {
            p->alarm_tick = p->alarm_interval ? ticks + p->alarm_interval : 0;
            if (live(p))
                signal_send_process(p, SIGALRM);
            else
                p->alarm_tick = 0;
        }
    }
    if (!current || --current->slice_left <= 0)
        need_resched = 1;
    net_timer();
    event_tick();
    ptimer_tick();
    timex_tick();
}

/* On every way back to user mode: let others run, then deliver signals. */
void user_return(struct trapframe *tf)
{
    struct proc *p = current;
    if (p->set_child_tid) {             /* in its own memory: copy-on-write is resolved here */
        if (uvm_range_ok(p, p->set_child_tid, 4))
            *(int32_t *)p->set_child_tid = p->pid;
        p->set_child_tid = 0;
    }
    if (need_resched) {
        need_resched = 0;
        yield();
    }
    if (p->pt_flags & PT_INTERRUPT)
        ptrace_user_return(tf);
    signal_deliver(tf);
}

/* ---- the first process --------------------------------------------- */

static char *const init_envp[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "HOME=/",
                                   "TERM=vt100", 0 };

static void start_user(struct proc *p, uint64_t entry, uint64_t user_rsp)
{
    struct trapframe *tf = p->tf;
    memset(tf, 0, sizeof *tf);
    tf->rip = entry;
    tf->cs = USER_CS;
    tf->rflags = 0x202;                 /* IF */
    tf->rsp = user_rsp;
    tf->ss = USER_DS;
}

/* ---- exit and wait ------------------------------------------------- */

/* a robust futex the dying thread holds: FUTEX_OWNER_DIED, and a waiter woken */
static void owner_died(struct proc *p, uint64_t uaddr)
{
    if ((uaddr & 3) || !uvm_range_ok(p, uaddr, 4))
        return;
    uint32_t *w = (uint32_t *)uaddr;
    uint32_t v = *w;
    if ((v & 0x3FFFFFFF) != (uint32_t)p->pid)
        return;
    *w = (v & 0x80000000) | 0x40000000;
    if (v & 0x80000000)                 /* FUTEX_WAITERS */
        futex_wake(p->mm, uaddr, 1, 0xFFFFFFFF);
}

/* the robust list: struct robust_list_head { next, futex_offset,
   list_op_pending }, each entry's futex at entry + offset (bit 0: PI) */
static void robust_exit(struct proc *p)
{
    uint64_t head = p->robust_head;
    if (!head || !p->mm || !uvm_range_ok(p, head, 24))
        return;
    const uint64_t *h = (const uint64_t *)head;
    int64_t off = (int64_t)h[1];
    uint64_t pending = h[2] & ~1UL;
    uint64_t e = h[0] & ~1UL;
    for (int n = 0; e && e != head && n < 2048; n++) {
        if (!uvm_range_ok(p, e, 8))
            break;
        uint64_t next = *(const uint64_t *)e & ~1UL;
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
    if (group) {
        /* the whole process goes: the other threads get SIGKILL */
        if (!l->group_exit) {
            l->group_exit = 1;
            l->group_status = wstatus;
        }
        for (int i = 0; i < NPROC; i++)
            if (&procs[i] != p && procs[i].tgid == p->tgid && live(&procs[i]))
                signal_send(&procs[i], SIGKILL);
    }
    if (l->group_exit)
        wstatus = l->group_status;
    int last = group_alive(p->tgid, p) == 0;
    if (p == initproc) {
        int code = (wstatus & 0x7F) ? 128 + (wstatus & 0x7F) : (wstatus >> 8) & 0xFF;
        kprintf("gibux: pid 1 exited with status %d\n", code);
        kernel_shutdown(code);
    }
    if (trace_name && (strcmp(trace_name, "all") == 0 || strcmp(trace_name, p->name) == 0))
        kprintf("trace: %d %s: exit %s %d\n", p->pid, p->name,
                (wstatus & 0x7F) ? "signal" : "status",
                (wstatus & 0x7F) ? (wstatus & 0x7F) : (wstatus >> 8) & 0xFF);
    ptrace_exit(p, wstatus);
    robust_exit(p);
    seccomp_release(p);
    /* a thread's exit wakes whoever joins it */
    if (p->clear_child_tid && p->mm->refs > 1 && uvm_range_ok(p, p->clear_child_tid, 4)) {
        *(int32_t *)p->clear_child_tid = 0;
        futex_wake(p->mm, p->clear_child_tid, 1, 0xFFFFFFFF);
    }
    vfork_release(p);
    fdt_put(p->fdt);
    p->fdt = 0;
    sighand_put(p->sighand);
    p->sighand = 0;
    p->cwd = 0;
    p->root = 0;
    /* the controlling process of a terminal hangs it up */
    if (last && l->ctty && l->sid == l->pid && l->ctty->sid == l->sid) {
        signal_send_group(l->ctty->fg_pgrp, SIGHUP);
        l->ctty->sid = 0;
    }
    if (last) {
        l->ctty = 0;
        p->ctty = 0;
    }
    /* free the user half from the kernel's own page tables */
    vm_switch(vm_kernel_pml4());
    mm_put(p->mm);
    p->mm = 0;

    if (p != l) {                       /* a thread's time stays the process's */
        l->gone_utime += p->utime;
        l->gone_stime += p->stime;
    }
    p->exit_status = wstatus;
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
    ptimer_drop(l->tgid);
    ipc_exit(l->tgid);
    wakeup(&poll_chan);                 /* pidfds */

    /* the orphans go to the nearest subreaper above, or to init */
    struct proc *heir = initproc;
    for (struct proc *a = l->parent; a; a = a->parent)
        if (a->child_subreaper && a->state != P_ZOMBIE && a->state != P_UNUSED) {
            heir = a;
            break;
        }
    int orphan_zombie = 0;
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].parent == l) {
            procs[i].parent = heir;
            if (procs[i].pdeathsig && procs[i].state != P_ZOMBIE) {
                struct ksiginfo k = { SI_USER, l->tgid, (int32_t)l->uid, 0, 0, 0, 0, 0 };
                signal_send_process_info(&procs[i], procs[i].pdeathsig, &k);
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
            struct ksiginfo k = { 1, 0, 0, 0, 0, 0, 0, 0 };
            signal_send_process_info(heir, SIGCHLD, &k);
        }
    }

    if (l->parent) {
        int sig = l->exit_status & 0x7F;
        struct ksiginfo k = { !sig ? 1 : (l->exit_status & 0x80) ? 3 : 2, l->tgid, (int32_t)l->uid,
                              !sig ? (l->exit_status >> 8) & 0xFF : sig, 0, 0, 0, 0 };
        signal_send_process_info(l->parent, SIGCHLD, &k);   /* CLD_EXITED, KILLED, DUMPED */
        wakeup(l->parent);
    }
    sched();
    panic("a zombie ran");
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
    do_exit(sig & 0x7F, 1);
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

void proc_times(struct proc *l, uint64_t *utime, uint64_t *stime)
{
    *utime = l->utime + l->gone_utime;
    *stime = l->stime + l->gone_stime;
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (q != l && q->tgid == l->tgid && q->state != P_UNUSED && q->state != P_ZOMBIE &&
            q->state != P_EMBRYO) {
            *utime += q->utime;
            *stime += q->stime;
        }
    }
}

/* struct rusage: user and system time; the rest stays 0 */
void rusage_fill(void *ru, uint64_t utime, uint64_t stime)
{
    int64_t *r = ru;
    memset(ru, 0, 144);
    r[0] = (int64_t)(utime / HZ);
    r[1] = (int64_t)(utime % HZ) * (1000000 / HZ);
    r[2] = (int64_t)(stime / HZ);
    r[3] = (int64_t)(stime % HZ) * (1000000 / HZ);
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
    for (;;) {
        int have = 0;
        for (int i = 0; i < NPROC; i++) {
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
                    w->pid = q->pid;
                    w->status = q->pt_status;
                    w->code = 4;        /* CLD_TRAPPED */
                    ru_of(ru, q);
                    return 0;
                }
                if (q->state == P_ZOMBIE && q->parent != p && (options & WEXITED) &&
                    !(q->pid == q->tgid && group_alive(q->tgid, q))) {
                    w->pid = q->pid;
                    w->status = q->exit_status;
                    int sig = q->exit_status & 0x7F;
                    w->code = !sig ? CLD_EXITED : (q->exit_status & 0x80) ? CLD_DUMPED : CLD_KILLED;
                    ru_of(ru, q);
                    if (!(options & WNOWAIT)) {
                        q->tracer = 0;
                        if (!q->parent)
                            proc_free(q);       /* a thread: the tracer reaps it */
                        else
                            wakeup(q->parent);  /* now its parent may */
                    }
                    return 0;
                }
            }
            if (q->parent != p)
                continue;
            have = 1;
            w->uid = q->uid;
            if (q->state == P_ZOMBIE && q->tracer && !mine)
                continue;               /* its tracer hears of it first */
            if (q->state == P_ZOMBIE && !group_alive(q->tgid, q) && (options & WEXITED)) {
                w->pid = q->pid;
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
                w->pid = q->pid;
                w->status = (q->stop_sig << 8) | 0x7F;
                w->code = CLD_STOPPED;
                ru_of(ru, q);
                return 0;
            }
            if (q->job_report == JOB_CONTINUED && (options & WCONTINUED)) {
                if (!(options & WNOWAIT))
                    q->job_report = 0;
                w->pid = q->pid;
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
        if (sleep_on(p) < 0)
            return -EINTR;
        if (me != p && signal_pending(me))
            return -EINTR;
    }
}

long proc_wait4(int pid, uint64_t status_va, int options, uint64_t rusage_va)
{
    struct proc *me = current;
    if ((status_va && !uvm_range_ok(me, status_va, 4)) ||
        (rusage_va && !uvm_range_ok(me, rusage_va, 144)))
        return -EFAULT;
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | 0xE0000000))  /* __WALL and kin */
        return -EINVAL;
    struct waited w;
    long r = do_wait(pid, options | WEXITED, &w, rusage_va ? (void *)rusage_va : 0);
    if (r < 0)
        return r;
    if (w.pid && status_va)
        *(int32_t *)status_va = w.status;
    return w.pid;
}

/* waitid(idtype, id, siginfo, options, rusage) */
#define P_ALL  0
#define P_PID  1
#define P_PGID 2

long proc_waitid(int idtype, int id, uint64_t info_va, int options, uint64_t rusage_va)
{
    struct proc *me = current;
    if ((info_va && !uvm_range_ok(me, info_va, 128)) ||
        (rusage_va && !uvm_range_ok(me, rusage_va, 144)))
        return -EFAULT;
    if (options & ~(WNOHANG | WSTOPPED | WEXITED | WCONTINUED | WNOWAIT | 0xE0000000))
        return -EINVAL;
    if (!(options & (WEXITED | WSTOPPED | WCONTINUED)))
        return -EINVAL;
    int pid, nonblock = 0;
    switch (idtype) {
    case P_ALL:  pid = -1; break;
    case P_PID:  if (id <= 0) return -EINVAL; pid = id; break;
    case P_PGID: if (id < 0) return -EINVAL; pid = id ? -id : 0; break;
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
    long r = do_wait(pid, options | (nonblock ? WNOHANG : 0), &w, rusage_va ? (void *)rusage_va : 0);
    if (r < 0)
        return r;
    if (nonblock && !w.pid && !(options & WNOHANG))
        return -EAGAIN;
    if (info_va) {
        int32_t *si = (int32_t *)info_va;
        memset(si, 0, 128);
        if (w.pid) {
            si[0] = SIGCHLD;
            si[2] = w.code;
            si[4] = w.pid;
            si[5] = (int32_t)w.uid;
            si[6] = w.code == CLD_EXITED ? (w.status >> 8) & 0xFF :
                    w.code == CLD_STOPPED ? (w.status >> 8) & 0xFF :
                    w.code == CLD_CONTINUED ? SIGCONT : w.status & 0x7F;
        }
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
#define CLONE_SYSVSEM        0x00040000
/* namespaces: a kernel built without them refuses them, as this one does */
#define CLONE_NEWS           (0x00020000 | 0x02000000 | 0x04000000 | 0x08000000 | \
                              0x10000000 | 0x20000000 | 0x40000000 | 0x00000080)

/* fork, vfork and clone: a new process, or a new thread of this one */
long proc_fork(uint64_t flags, uint64_t child_stack, uint64_t ptid, uint64_t ctid, uint64_t tls,
               uint64_t pidfd)
{
    struct proc *p = current, *l = proc_leader(current);
    if (flags & CLONE_NEWS)
        return -EINVAL;
    if ((flags & CLONE_PIDFD) && ((flags & CLONE_THREAD) || !uvm_range_ok(p, pidfd, 4)))
        return (flags & CLONE_THREAD) ? -EINVAL : -EFAULT;
    if ((flags & CLONE_THREAD) && !(flags & CLONE_SIGHAND))
        return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM))
        return -EINVAL;
    if ((flags & CLONE_PARENT_SETTID) && !uvm_range_ok(p, ptid, 4))
        return -EFAULT;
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
        c->mm->mmap_next = p->mm->mmap_next;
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
    }
    if (!c->fdt || !c->sighand) {
        vm_switch(p->mm->pml4);
        mm_put(c->mm);
        proc_free(c);
        return -ENOMEM;
    }
    if (flags & CLONE_THREAD) {
        c->tgid = p->tgid;
        c->parent = 0;                  /* threads are not waited for */
        procfs_add(c);                  /* /proc/<tid>, there but not listed */
    } else {
        c->parent = (flags & CLONE_PARENT) ? l->parent : l;
        procfs_add(c);
    }
    c->cwd = p->cwd;
    c->root = p->root;
    c->umask = p->umask;
    c->uid = p->uid, c->euid = p->euid, c->suid = p->suid, c->fsuid = p->fsuid;
    c->gid = p->gid, c->egid = p->egid, c->sgid = p->sgid, c->fsgid = p->fsgid;
    c->ngroups = p->ngroups;
    memcpy(c->groups, p->groups, sizeof c->groups);
    cred_fork(c, p);
    seccomp_fork(c, p);
    c->pdeathsig = 0;
    c->child_subreaper = 0;
    c->no_new_privs = p->no_new_privs;
    c->dumpable = p->dumpable;
    c->timerslack = p->timerslack;
    c->thp_disable = p->thp_disable;
    memcpy(c->rlim, p->rlim, sizeof c->rlim);
    c->nice = p->nice;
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

    fxsave(p->fx);
    memcpy(c->fx, p->fx, 512);
    c->fs_base = (flags & CLONE_SETTLS) ? tls : rdmsr(MSR_FS_BASE);
    c->gs_base = rdmsr(MSR_GS_BASE);
    *c->tf = *p->tf;
    c->tf->rax = 0;
    if (child_stack)
        c->tf->rsp = child_stack;
    if (flags & CLONE_PARENT_SETTID)
        *(int32_t *)ptid = c->pid;
    if ((flags & CLONE_CHILD_SETTID) && (flags & CLONE_VM) && uvm_range_ok(p, ctid, 4))
        *(int32_t *)ctid = c->pid;      /* (shared memory: at once, as well) */
    if (flags & CLONE_CHILD_SETTID)
        c->set_child_tid = ctid;
    if (flags & CLONE_CHILD_CLEARTID)
        c->clear_child_tid = ctid;
    int pid = c->pid;
    c->tf->rflags &= ~(uint64_t)0x100;  /* a parent's single step is not the child's */
    int event = ptrace_fork(p, c, flags);
    if (flags & CLONE_PIDFD) {
        long fd = pidfd_create(pid, 0);
        *(int32_t *)pidfd = fd < 0 ? -1 : (int32_t)fd;  /* (the child runs regardless) */
    }
    if (flags & CLONE_VFORK) {
        c->vfork_parent = p;
        p->vfork_done = 0;
    }
    c->state = P_RUNNABLE;
    if (event)
        ptrace_event(event, (uint64_t)pid);
    if (flags & CLONE_VFORK) {
        /* the parent waits until the child has exec'd or exited */
        while (!p->vfork_done)
            if (sleep_on(&p->vfork_done) < 0)
                break;
        if (event)
            ptrace_event(5, (uint64_t)pid);     /* PTRACE_EVENT_VFORK_DONE */
    }
    return pid;
}

/* unshare: what is shared with other processes or threads becomes this
   one's own. Descriptors are copied; the rest is never shared here, or is
   shared only by threads (and then cannot be unshared). */
long proc_unshare(uint64_t flags)
{
    struct proc *p = current;
    if (flags & CLONE_NEWS)
        return -EINVAL;
    if (flags & ~(uint64_t)(CLONE_FILES | CLONE_FS | CLONE_SYSVSEM | CLONE_VM | CLONE_SIGHAND |
                            CLONE_THREAD))
        return -EINVAL;
    if (flags & (CLONE_VM | CLONE_SIGHAND | CLONE_THREAD)) {
        int threads = 0;
        for (int i = 0; i < NPROC; i++)
            if (procs[i].tgid == p->tgid && live(&procs[i]))
                threads++;
        if (threads > 1 || ((flags & CLONE_VM) && p->mm->refs > 1) ||
            ((flags & CLONE_SIGHAND) && p->sighand->refs > 1))
            return -EINVAL;
    }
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
   strings. *out is NULL-terminated; free it with kfree. */
static int copy_strv(uint64_t uv, char ***out, size_t *budget)
{
    struct proc *p = current;
    size_t n = 0, bytes = 0;
    if (uv) {
        for (;; n++) {
            if (n >= ARGV_MAX || !uvm_range_ok(p, uv + n * 8, 8))
                return -E2BIG;
            uint64_t s = ((uint64_t *)uv)[n];
            if (!s)
                break;
            if (!uvm_string_ok(p, s, *budget - bytes))
                return -E2BIG;
            bytes += strlen((const char *)s) + 1;
        }
    }
    *budget -= bytes;
    char **v = kmalloc((n + 1) * sizeof(char *) + bytes);
    if (!v)
        return -ENOMEM;
    char *dst = (char *)(v + n + 1);
    for (size_t i = 0; i < n; i++) {
        const char *s = (const char *)((uint64_t *)uv)[i];
        size_t len = strlen(s) + 1;
        memcpy(dst, s, len);
        v[i] = dst;
        dst += len;
    }
    v[n] = 0;
    *out = v;
    return 0;
}

/* "#!interp [arg]" in the first line: the interpreter and its argument */
static int shebang(struct inode *ip, char *buf, size_t bufsz, char **interp, char **arg)
{
    long n = fs_read(ip, 0, buf, bufsz - 1);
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

static int find_exec(struct inode *cwd, const char *path, struct inode **ip)
{
    int r = fs_lookup(cwd, path, ip);
    if (r < 0)
        return r;
    if (((*ip)->mode & S_IFMT) != S_IFREG)
        return -EACCES;
    return may(*ip, 1);
}

/* Replace p's program with path (kernel strings), found from dir, or with
   the inode given. On failure p is unchanged. */
static long do_exec(struct proc *p, struct inode *dir, struct inode *given, const char *path,
                    char *const argv[], char *const envp[])
{
    char **xargv = 0;
    char *sb = 0;
    long r;
    struct inode *ip = given;
    if (given) {
        if ((ip->mode & S_IFMT) != S_IFREG)
            r = -EACCES;
        else
            r = may(ip, 1);
        if (r < 0)
            goto out;
    } else if ((r = find_exec(dir, path, &ip)) < 0) {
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
        if ((r = find_exec(p->cwd, interp, &ip)) < 0)
            goto out;
    }

    /* build the new image in a fresh address space; keep the old one until
       it has worked */
    struct mm *old = p->mm;
    p->mm = mm_new();
    uint64_t entry, user_rsp;
    r = p->mm ? elf_exec(p, ip, run_argv, envp, &entry, &user_rsp) : -ENOMEM;
    if (r < 0) {
        mm_put(p->mm);
        p->mm = old;
        goto out;
    }
    if (old) {                          /* the old image's robust futexes and joiners, as at exit */
        struct mm *nm = p->mm;
        p->mm = old;
        robust_exit(p);
        if (p->clear_child_tid && old->refs > 1 && uvm_range_ok(p, p->clear_child_tid, 4)) {
            *(int32_t *)p->clear_child_tid = 0;
            futex_wake(old, p->clear_child_tid, 1, 0xFFFFFFFF);
        }
        p->clear_child_tid = 0;
        p->mm = nm;
    }
    vm_switch(p->mm->pml4);
    if (old) {
        /* the other threads go; their process is now this image */
        for (int i = 0; i < NPROC; i++) {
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

    for (int i = 0; i < NFILE; i++)
        if (p->fdt->files[i] && p->fdt->cloexec[i]) {
            file_close(p->fdt->files[i]);
            p->fdt->files[i] = 0;
            p->fdt->cloexec[i] = 0;
        }
    for (int s = 1; s <= NSIG; s++)
        if (p->sighand->act[s].handler != SIG_IGN)
            memset(&p->sighand->act[s], 0, sizeof p->sighand->act[s]);
    ptimer_drop(p->tgid);
    cred_exec(p, ip);                   /* set-user-id and set-group-id programs */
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
    if (fs_name(ip, p->exe, sizeof p->exe) < 0) {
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
    p->fs_base = p->gs_base = 0;
    wrmsr(MSR_FS_BASE, 0);
    wrmsr(MSR_GS_BASE, 0);
    fxrstor(fx_clean);
    start_user(p, entry, user_rsp);
    r = 0;
    if (p->tracer) {
        fxsave(p->fx);                  /* the tracer reads the new image's state */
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
    if (!uvm_string_ok(p, (uint64_t)upath, 4096))
        return -EFAULT;
    char *path = kstrdup(upath);
    char **argv = 0, **envp = 0;
    long r;
    size_t budget = ARG_MAX;
    if (!path)
        return -ENOMEM;
    if ((r = copy_strv((uint64_t)uargv, &argv, &budget)) == 0 &&
        (r = copy_strv((uint64_t)uenvp, &envp, &budget)) == 0)
        r = do_exec(p, p->cwd, 0, path, argv, envp);
    kfree(argv);
    kfree(envp);
    kfree(path);
    return r;
}

long proc_execveat(struct inode *dir, struct inode *ip, const char *kpath, char *const uargv[],
                   char *const uenvp[])
{
    struct proc *p = current;
    char *path = kstrdup(kpath);
    char **argv = 0, **envp = 0;
    long r;
    size_t budget = ARG_MAX;
    if (!path)
        return -ENOMEM;
    if ((r = copy_strv((uint64_t)uargv, &argv, &budget)) == 0 &&
        (r = copy_strv((uint64_t)uenvp, &envp, &budget)) == 0)
        r = do_exec(p, dir, ip, path, argv, envp);
    kfree(argv);
    kfree(envp);
    kfree(path);
    return r;
}

void proc_start_init(const char *path, char *const argv[], const char *cwd)
{
    fpu_reset();
    fxsave(fx_clean);

    struct proc *p = proc_alloc();
    if (!p)
        panic("init: out of memory");
    initproc = p;
    cred_init(p);
    p->dumpable = 1;
    p->timerslack = 50000;
    p->pgid = p->sid = p->pid;
    p->fdt = fdt_copy(0);
    p->sighand = sighand_copy(0);
    if (!p->fdt || !p->sighand)
        panic("init: out of memory");
    procfs_add(p);
    p->cwd = fs_root();
    if (cwd && fs_lookup(fs_root(), cwd, &p->cwd) < 0)
        panic("init: no such working directory");
    p->fdt->files[0] = file_console();
    p->fdt->files[1] = file_console();
    p->fdt->files[2] = file_console();
    p->ctty = &console_tty;
    console_tty.fg_pgrp = p->pgid;
    console_tty.sid = p->sid;
    current = p;                        /* do_exec works on the current process */
    long r = do_exec(p, p->cwd, 0, path, argv, init_envp);
    current = 0;
    if (r < 0) {
        kprintf("gibux: init: %s: cannot execute (error %ld)\n", path, -r);
        panic("no init program");
    }
    p->state = P_RUNNABLE;
    kprintf("gibux: starting %s (pid 1)\n", path);
}


/* ---- futexes ------------------------------------------------------- */

/* Sleep while *uaddr == val, until a wake on (mm, uaddr), a signal or the
   tick (0: no timeout). */
long futex_wait(uint64_t uaddr, uint32_t val, uint64_t tick, uint32_t bitset)
{
    struct proc *p = current;
    if ((uaddr & 3) || !uvm_range_ok(p, uaddr, 4))
        return -EFAULT;
    if (*(volatile uint32_t *)uaddr != val)
        return -EAGAIN;
    if (bitset == 0)
        return -EINVAL;
    p->futex_mm = p->mm;
    p->futex_addr = uaddr;
    p->futex_bitset = bitset;
    p->futex_woken = 0;
    int r = sleep_until(&p->futex_woken, tick);
    p->futex_mm = 0;
    if (p->futex_woken)
        return 0;
    if (r < 0)
        return -EINTR;
    return -ETIMEDOUT;
}

long futex_wake(struct mm *mm, uint64_t uaddr, int n, uint32_t bitset)
{
    int woken = 0;
    for (int i = 0; i < NPROC && woken < n; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_SLEEPING && q->futex_mm == mm && q->futex_addr == uaddr &&
            (q->futex_bitset & bitset)) {
            q->futex_woken = 1;
            q->futex_mm = 0;
            q->state = P_RUNNABLE;
            woken++;
        }
    }
    return woken;
}

/* wake n waiters on uaddr; move up to n2 of the rest to uaddr2 */
long futex_requeue(uint64_t uaddr, int n, uint64_t uaddr2, int n2)
{
    struct mm *mm = current->mm;
    long woken = futex_wake(mm, uaddr, n, 0xFFFFFFFF);
    int moved = 0;
    for (int i = 0; i < NPROC && moved < n2; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_SLEEPING && q->futex_mm == mm && q->futex_addr == uaddr) {
            q->futex_addr = uaddr2;
            moved++;
        }
    }
    return woken + moved;
}
