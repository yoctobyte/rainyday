/* Rainyday: cgroup v2, the unified hierarchy (ticket 0071), as much of it
   as a service manager needs to keep track of its processes: systemd puts
   each unit in a cgroup, learns when one empties (cgroup.events, through
   inotify), and stops a unit by killing its cgroup (cgroup.kill).

   The hierarchy is one RAM filesystem (mounted as cgroup2, its root at
   boot holding every process). A directory made in it is a cgroup: the
   kernel adds its control files, and refuses its removal while processes
   or child cgroups are in it. Each process is in one cgroup (inherited at
   fork, all its threads together); writing a pid to cgroup.procs moves it;
   clone3's CLONE_INTO_CGROUP starts a child in another.

   Two controllers. memory (memcg.c: MemoryMax=, docker --memory), and
   pids (systemd's TasksMax=): listed in cgroup.controllers
   at the root and wherever the parent has it in cgroup.subtree_control;
   its children then have pids.max, pids.current (the threads in the
   subtree: the count kept anyway), pids.peak and pids.events, and a fork
   that would take a cgroup past its pids.max fails with EAGAIN (counted
   in that cgroup's pids.events, told by inotify). Linux's rules for
   turning it on: not in a non-root cgroup that holds processes, not off
   while a child has it on, and no process moves into a cgroup that has
   it on (EBUSY). The others (cpu, io) are not here; threaded
   cgroups and the freezer are not either (their files absent, which is
   how Linux says a kernel lacks them). Delegation works as Linux's: the
   files are ordinary files, chown gives a subtree to its user. */
#include <stdint.h>
#include "proc.h"
#include "cred.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "panic.h"
#include "lib/string.h"
#include "cgroup.h"
#include "asm/clock.h"
#include "asm/trap.h"
#include "psi.h"
#include "dev/blk.h"
#include "bpfdev.h"
#include "memcg.h"
#include "ns.h"

struct cgroup {
    struct cgroup *parent;              /* 0: the root */
    struct inode *dir;
    struct inode *events;               /* cgroup.events, told when populated changes */
    struct inode *procs;                /* cgroup.procs: who may move processes here (may_move) */
    int tasks;                          /* threads in this cgroup itself */
    int subtree;                        /* in it and below */
    int children;                       /* child cgroups */
    int refs;                           /* the directory and each control file */
    int dead;                           /* removed: its files say nothing more */
    int on;                             /* the controllers in its cgroup.subtree_control (C_...) */
    int pids_files;                     /* its own pids.* files there (pids on in the parent) */
    int pids_max;                       /* -1: max */
    int pids_peak;
    int pids_hit;                       /* forks refused at its limit (pids.events) */
    struct inode *pids_events;
    struct memcg *mem;                  /* its own memory controller (memory on in the parent; memcg.c) */
    int cpu_files;                      /* cpu.max there (cpu on in the parent) */
    uint64_t quota, period;             /* cpu.max, ns: so much CPU time in each period; quota 0: max */
    uint64_t period_at, used;           /* the period that runs, and what it and below used of its quota */
    uint64_t burst, bank;               /* cpu.max.burst, ns; what earlier periods left unused, at most burst */
    uint64_t nr_bursts, burst_ns;       /* cpu.stat: periods that drew on the bank, and how much */
    uint64_t throttled_at, throttled_in;    /* since when it waits (0: it does not); the period last counted for it */
    uint64_t nr_periods, nr_throttled, throttled_ns;    /* cpu.stat */
    uint32_t weight;                    /* cpu.weight, 1 to 10000 (100) */
    uint8_t idle;                       /* cpu.idle: weighed as Linux's idle groups (3 of 1024), its weight aside */
    uint64_t wused, w_at;               /* its and below's CPU time, halved every W_HALF ns: the last, w_at */
    struct cgdev *progs[CGROUP_SLOTS];  /* its device and packet programs (bpfdev.c) */
    uint64_t gone_user, gone_sys;       /* ns of threads that exited in it and below (cpu.stat) */
    struct psi psi;                     /* cpu, memory and io.pressure (psi.c) */
    int io_files;                       /* io.max and io.stat there (io on in the parent) */
    int cpuset_files;                   /* cpuset.* there (cpuset on in the parent) */
    int freeze;                         /* cgroup.freeze */
    int frozen_told;                    /* cgroup.events' frozen, as last told */
    uint64_t cpus;                      /* cpuset.cpus (bit i: CPU i); 0: none named, the parent's */
    int mems;                           /* cpuset.mems named (node 0: the only one there is) */
    struct iodev *io;                   /* its disks' limits and counts, IO_DEVS of them; 0: none yet */
};

enum { C_CPU = 1, C_MEM = 2, C_PIDS = 4, C_IO = 8, C_CPUSET = 16 };     /* controllers */

static struct cgroup root_cg;
static int live(struct proc *p);

static struct cgroup *cg_of(struct proc *p)
{
    return p->cg ? p->cg : &root_cg;
}

static void put(struct cgroup *cg)
{
    while (--cg->refs == 0 && cg != &root_cg) {     /* (each holds its parent: a socket's cgroup may be long removed) */
        struct cgroup *up = cg->parent;
        cgdev_drop(cg->progs);
        cg->dir->pins--;                /* (removed: named by those still in it, till now) */
        inode_reclaim(cg->dir);
        kfree(cg);
        cg = up;
    }
}

struct cgroup *cgroup_current(void) { return cg_of(current); }
struct cgroup *cgroup_parent(struct cgroup *cg) { return cg->parent; }

struct memcg *cgroup_memcg(struct proc *p)
{
    for (struct cgroup *c = p->cg; c; c = c->parent)
        if (c->mem)
            return c->mem;
    return 0;
}

int cgroup_holds(struct cgroup *cg, struct proc *p)
{
    for (struct cgroup *c = cg_of(p); c; c = c->parent)
        if (c == cg)
            return 1;
    return 0;
}
struct cgdev **cgroup_progs(struct cgroup *cg) { return cg->progs; }
struct cgroup *cgroup_hold(struct cgroup *cg) { cg->refs++; return cg; }
void cgroup_put(struct cgroup *cg) { if (cg) put(cg); }

struct cgroup *cgroup_of_fd(long fd)
{
    struct file *f = fd_get_raw(fd);
    return f && f->kind == FILE_INODE && f->inode && (f->inode->mode & S_IFMT) == S_IFDIR ? f->inode->cg : 0;
}

/* n threads come into (n > 0) or leave (n < 0) cg: the counts up the tree;
   a cgroup whose subtree becomes empty, or no longer empty, says so */
static void count(struct cgroup *cg, int n)
{
    cg->tasks += n;
    for (struct cgroup *c = cg; c; c = c->parent) {
        int was = c->subtree != 0;
        c->subtree += n;
        if (c->subtree > c->pids_peak)
            c->pids_peak = c->subtree;
        if (c->subtree < 0)
            panic("cgroup: count below zero");
        if ((c->subtree != 0) != was && c->events)
            fsn_inode(c->events, FSN_MODIFY);
    }
}

/* ---- cpu.max: CPU time in each period ---- */

/* A thread's time is counted on its way back to user mode (each tick is
   one), at its exit and when it changes cgroups, in its cgroup and those
   above that have a quota. One with a quota used up holds its threads
   there, where they hold nothing else, until a period brings new quota;
   what they used too much comes off the next period's. Real-time threads
   are neither counted nor held, as Linux's. */
int cgroup_cpu_quotas;                  /* cgroups with a cpu.max, or a cpu.weight not 100: none, nothing to count */

static uint64_t cpu_total(struct proc *p);
static void counting(int d)             /* one more (or less) of those */
{
    if (d > 0 && !cgroup_cpu_quotas++)
        for (int i = 0; i < proc_hi; i++)       /* (nobody was counted until now) */
            procs[i].cpu_charged = cpu_total(&procs[i]);
    if (d < 0)
        cgroup_cpu_quotas--;
}

static uint64_t cpu_total(struct proc *p)
{
    uint64_t u, k;
    thread_times(p, &u, &k);
    return u + k;
}

/* the periods gone by since the last look */
static void cpu_roll(struct cgroup *c, uint64_t now)
{
    if (now - c->period_at < c->period)
        return;
    uint64_t n = (now - c->period_at) / c->period;
    c->period_at += n * c->period;
    if (c->used)
        c->nr_periods++;
    if (c->used > c->quota) {           /* (a burst: what went past the quota, out of the bank) */
        uint64_t b = c->used - c->quota < c->bank ? c->used - c->quota : c->bank;
        if (b) {
            c->nr_bursts++;
            c->burst_ns += b;
        }
    }
    /* as Linux's refill: what is left at the period's end, plus a quota
       for each idle period after it, kept up to the burst; an overrun
       past quota and bank comes off the periods that follow */
    if (c->used <= c->quota + c->bank) {
        uint64_t left = c->quota + c->bank - c->used, more = (n - 1) * c->quota;
        left = more > c->burst ? c->burst : left + more;
        c->bank = left > c->burst ? c->burst : left;
        c->used = 0;
    } else {
        uint64_t debt = c->used - c->quota - c->bank, more = (n - 1) * c->quota;
        c->bank = 0;
        if (debt <= more) {
            c->bank = more - debt > c->burst ? c->burst : more - debt;
            c->used = 0;
        } else {
            c->used = debt - more;
        }
    }
    if (c->throttled_at && c->used < c->quota + c->bank) {
        if (c->period_at > c->throttled_at)
            c->throttled_ns += c->period_at - c->throttled_at;
        c->throttled_at = 0;
    }
}

/* ---- cpu.weight: sharing by weight, where threads wait for a CPU ----

   Not in the scheduler's pick, but where cpu.max holds: each cgroup under
   one with cpu on counts its (and below's) CPU time, halved every W_HALF
   so that an idle one saves up no more than that. On its way back to user
   mode (at most once in W_LOOK) a thread looks up its cgroups: where one
   is ahead of a sibling (more time for its weight, by W_SLACK) whose
   threads wait for a CPU (or are held so), it is held for W_HOLD and
   looks again. Nothing waits where nobody else wants the CPU: as Linux's
   weights, which share only what is short. */
#define W_HALF  100000000ULL            /* ns */
#define W_LOOK  1000000ULL
#define W_SLACK 2000000ULL              /* (of time at weight 100) */
#define W_HOLD  1000000ULL

/* the halving goes by the time there was: on a host that took most of it,
   100 ms by the clock hold a turn of one or two, and who was behind was
   forgotten before it got its own (3 to 1 came out as 3 to 2) */
static uint64_t w_clock(void)
{
    return clock_ns() - stolen_most();
}

static void w_decay(struct cgroup *c, uint64_t now)
{
    if ((int64_t)(now - c->w_at) < (int64_t)W_HALF)     /* (stolen time may be noted late: back a little) */
        return;
    uint64_t n = (now - c->w_at) / W_HALF;
    c->wused = n >= 64 ? 0 : c->wused >> n;
    c->w_at += n * W_HALF;
}

/* Linux's sched_prio_to_weight, nice -20 to 19 (1024 at 0) */
static const uint32_t prio_weight[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
    9548, 7620, 6100, 4904, 3906, 3121, 2501, 1991, 1586, 1277,
    1024, 820, 655, 526, 423, 335, 272, 215, 172, 137,
    110, 87, 70, 56, 45, 36, 29, 23, 18, 15,
};

static uint32_t nice_weight(int nice)   /* cpu.weight.nice's: as cpu.weight (100 at 0), 1 at least */
{
    uint32_t w = (prio_weight[nice + 20] * 100 + 512) / 1024;
    return w < 1 ? 1 : w > 10000 ? 10000 : w;
}

static int weight_nice(uint32_t w)      /* the nearest one back */
{
    uint64_t shares = (uint64_t)w * 1024 / 100;
    int best = 0;
    for (int i = 1; i < 40; i++) {
        uint64_t d = shares > prio_weight[i] ? shares - prio_weight[i] : prio_weight[i] - shares;
        uint64_t b = shares > prio_weight[best] ? shares - prio_weight[best] : prio_weight[best] - shares;
        if (d < b)
            best = i;
    }
    return best - 20;
}

static uint64_t w_norm(struct cgroup *c)        /* its time as at weight 100 */
{
    return c->wused * 10000 / (c->idle ? 29 : c->weight * 100);
}

/* is one of p's cgroups ahead of a sibling that wants the CPU? */
static int w_ahead(struct proc *p, uint64_t now)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q == p || !live(q) || q->rt_prio || !(q->state == P_RUNNABLE || q->cpu_wheld))
            continue;
        /* q's cgroups that are siblings of one of p's */
        for (struct cgroup *x = cg_of(q); x && x->cpu_files; x = x->parent)
            for (struct cgroup *a = cg_of(p); a && a->cpu_files; a = a->parent)
                if (a->parent == x->parent && a != x) {
                    w_decay(a, now);
                    w_decay(x, now);
                    if (w_norm(a) > w_norm(x) + W_SLACK)
                        return 1;
                }
    }
    return 0;
}

static void cpu_charge(struct proc *p)
{
    uint64_t total = cpu_total(p), d = total > p->cpu_charged ? total - p->cpu_charged : 0, now = clock_ns();
    p->cpu_charged = total;
    if (p->rt_prio)
        return;
    for (struct cgroup *c = cg_of(p); c; c = c->parent) {
        if (c->quota) {
            cpu_roll(c, now);
            c->used += d;
        }
        if (c->cpu_files) {
            w_decay(c, w_clock());
            c->wused += d;
        }
    }
}

/* user_return's, with a quota somewhere: current counted, and held while
   its cgroup or one above has none left (SIGKILL ends that) */
void cgroup_cpu_wait(void)
{
    struct proc *p = current;
    cpu_charge(p);
    while (!p->rt_prio) {
        uint64_t now = clock_ns(), until = 0;
        for (struct cgroup *c = cg_of(p); c; c = c->parent) {
            if (!c->quota)
                continue;
            cpu_roll(c, now);
            if (c->used < c->quota + c->bank)
                continue;
            if (!c->throttled_at)
                c->throttled_at = now;
            if (c->throttled_in != c->period_at) {
                c->throttled_in = c->period_at;
                c->nr_throttled++;
            }
            uint64_t t = c->period_at + (c->used - c->bank) / c->quota * c->period;
            if (t > until)
                until = t;
        }
        if (!until && (p->cpu_wheld || now - p->cpu_wlook >= W_LOOK)) {
            p->cpu_wlook = now;
            if (w_ahead(p, w_clock()))
                until = now + W_HOLD;
        }
        p->cpu_wheld = until != 0;
        if (!until || sleep_killable_ns(&cgroup_cpu_quotas, until) < 0)
            break;
        cpu_charge(p);
    }
    p->cpu_wheld = 0;
}

static void cpu_set(struct cgroup *cg, uint64_t quota, uint64_t period)
{
    if (quota && !cg->quota)
        counting(1);
    if (!quota && cg->quota)
        counting(-1);
    if (cg->throttled_at)
        cg->throttled_ns += clock_ns() - cg->throttled_at;
    cg->quota = quota;
    cg->period = period;
    cg->bank = 0;
    cg->period_at = clock_ns();
    cg->used = cg->throttled_at = cg->throttled_in = 0;
    wakeup(&cgroup_cpu_quotas);
}

static void weight_set(struct cgroup *cg, uint32_t w, int idle)
{
    if ((w != 100 || idle) != (cg->weight != 100 || cg->idle))
        counting(w != 100 || idle ? 1 : -1);
    cg->weight = w;
    cg->idle = (uint8_t)idle;
    wakeup(&cgroup_cpu_quotas);
}

/* "50000 100000", "max", "max 100000", "50000" (the period as it was): microseconds */
static int cpu_max(struct cgroup *cg, const char *w)
{
    uint64_t v[2] = { 0, cg->period / 1000 };
    for (int i = 0; i < 2 && *w; i++) {
        if (i == 0 && memcmp(w, "max", 3) == 0 && (!w[3] || w[3] == ' ')) {
            w += 3;
        } else {
            const char *b = w;
            for (v[i] = 0; *w >= '0' && *w <= '9'; w++)
                if ((v[i] = v[i] * 10 + (uint64_t)(*w - '0')) > 1000000000000ULL)
                    return -EINVAL;
            if (w == b || (i == 0 && v[0] < 1000))
                return -EINVAL;         /* (1 ms at least, as Linux) */
        }
        while (*w == ' ')
            w++;
    }
    if (*w || v[1] < 1000 || v[1] > 1000000)
        return -EINVAL;
    if (v[0] && cg->burst > v[0] * 1000)
        return -EINVAL;                 /* (a burst larger than the quota: no, as Linux) */
    cpu_set(cg, v[0] * 1000, v[1] * 1000);
    return 0;
}

/* ---- the processes ---- */

/* p into cg (out of the one it was counted in, if any: the kernel's own
   first processes were never counted, being made, not forked) */
int cgroup_freezing;
static int freeze_chan;
static int frozen_eff(struct cgroup *c);
static void freeze_kick(struct proc *p);

static void attach(struct proc *p, struct cgroup *cg)
{
    if (p->cg_in) {
        struct cgroup *old = cg_of(p);
        if (old == cg)
            return;
        if (cgroup_cpu_quotas)
            cpu_charge(p);
        count(old, -1);
        put(old);
    }
    p->cg = cg == &root_cg ? 0 : cg;
    cg->refs++;
    count(cg, 1);
    p->cg_in = 1;
    p->cpu_charged = cpu_total(p);
    cgroup_cpus_apply(p);               /* (its cpuset's CPUs) */
    if (cgroup_freezing) {
        if (frozen_eff(cg))
            freeze_kick(p);             /* (into a frozen cgroup: it stops too) */
        else if (p->frozen)
            wakeup(&freeze_chan);       /* (out of one: it goes on) */
    }
    if (cgroup_cpu_quotas)
        wakeup(&cgroup_cpu_quotas);     /* (it may wait in the old one's name) */
}

int cgroup_psi(struct proc *p, struct psi **out, int max)
{
    int k = 0;
    for (struct cgroup *c = p->cg; c && c != &root_cg && k < max; c = c->parent)
        out[k++] = &c->psi;
    return k;
}

/* a new thread or process: where its parent is, or (CLONE_INTO_CGROUP)
   where its parent asked */
void cgroup_fork(struct proc *child, struct proc *parent)
{
    struct cgroup *cg = parent->clone_cg ? parent->clone_cg : cg_of(parent);
    child->clone_cg = 0;
    child->cg_in = 0;
    attach(child, cg);
}

/* before a fork: room for one more thread in every cgroup it will be in
   (each one's pids.max), else -EAGAIN, told where the limit is */
int cgroup_can_fork(struct proc *parent)
{
    struct cgroup *cg = parent->clone_cg ? parent->clone_cg : cg_of(parent);
    for (struct cgroup *c = cg; c; c = c->parent)
        if (c->pids_files && c->pids_max >= 0 && c->subtree + 1 > c->pids_max) {
            c->pids_hit++;
            if (c->pids_events)
                fsn_inode(c->pids_events, FSN_MODIFY);
            return -EAGAIN;
        }
    return 0;
}

void cgroup_exit(struct proc *p)
{
    memcg_exit(p);
    if (cgroup_cpu_quotas)
        cpu_charge(p);
    uint64_t u, k;                      /* (its time stays with the cgroup: cpu.stat) */
    thread_times(p, &u, &k);
    for (struct cgroup *c = cg_of(p); c; c = c->parent) {
        c->gone_user += u;
        c->gone_sys += k;
    }
    if (p->cg_in) {
        struct cgroup *cg = cg_of(p);
        count(cg, -1);
        put(cg);
        p->cg_in = 0;
    }
    p->cg = 0;
    if (p->clone_cg) {
        put(p->clone_cg);
        p->clone_cg = 0;
    }
}

static int live(struct proc *p)
{
    return p->state != P_UNUSED && p->state != P_ZOMBIE;
}

/* every thread of process tgid into cg */
static int move(int tgid, struct cgroup *cg)
{
    int moved = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->tgid != tgid || !live(p) || !p->mm)
            continue;                   /* (kernel threads stay in the root) */
        attach(p, cg);
        moved++;
    }
    return moved ? 0 : -ESRCH;
}

static int in_subtree(struct cgroup *c, struct cgroup *top);

/* may current move a process from cgroup a to b? As Linux's cgroup v2:
   write access to cgroup.procs of their common ancestor (a delegated
   subtree's user moves only within it; others' processes stay where they
   are), and to b's own (its open checked that already for a write) */
static int may_move(struct cgroup *a, struct cgroup *b)
{
    struct cgroup *c = a;
    while (c && !in_subtree(b, c))
        c = c->parent;
    if (!c)
        c = &root_cg;
    if (!c->procs || !b->procs)
        return capable(CAP_SYS_ADMIN) ? 0 : -EACCES;
    int r = may(c->procs, 2);
    return r ? r : may(b->procs, 2);
}

/* clone3's CLONE_INTO_CGROUP: the next child of current starts in the
   cgroup that the directory fd names */
int cgroup_clone_into(struct inode *dir)
{
    struct cgroup *cg = dir ? dir->cg : 0;
    if (!cg || cg->dead)
        return -EBADF;
    if (cg->on && cg != &root_cg)
        return -EBUSY;                  /* (no processes where controllers are on for children, as Linux) */
    int r = may_move(cg_of(current), cg);
    if (r)
        return r;
    if (current->clone_cg)
        put(current->clone_cg);
    cg->refs++;
    current->clone_cg = cg;
    return 0;
}

void cgroup_clone_done(void)
{
    if (current->clone_cg) {
        put(current->clone_cg);
        current->clone_cg = 0;
    }
}

static int in_subtree(struct cgroup *c, struct cgroup *top)
{
    for (; c; c = c->parent)
        if (c == top)
            return 1;
    return 0;
}

/* ---- cgroup namespaces ---- */

struct cgroup *cgroup_ns_take(struct proc *p)
{
    struct cgroup *cg = cg_of(p);
    if (cg == &root_cg)
        return 0;                       /* (the root: as the first namespace) */
    cg->refs++;
    return cg;
}

void cgroup_ns_drop(struct cgroup *cg)
{
    if (cg)
        put(cg);
}

/* the caller's cgroup namespace's root */
static struct cgroup *ns_root(void)
{
    struct ns *ns = current ? ns_of(current, NS_CGROUP) : 0;
    return ns && ns->cgroup.root ? ns->cgroup.root : &root_cg;
}

struct inode *cgroup_mount_root(void)
{
    struct inode *r = cgroup_root();
    struct cgroup *cg = ns_root();
    return cg == &root_cg || cg->dead || !cg->dir ? r : cg->dir;
}

/* cg's path from the root of the whole tree */
static void full_path(struct cgroup *cg, char *path, size_t size)
{
    if (cg == &root_cg || fs_inner_path(cg->dir, path, size) < 0)
        memcpy(path, "/", 2);
}

/* /proc/<pid>/cgroup: "0::/path", the path as the reader's cgroup
   namespace sees it: from its root, and "/.." up to a cgroup outside it */
long cgroup_describe(struct proc *p, char *buf, size_t n)
{
    char path[256], root[256], out[512];
    full_path(cg_of(p), path, sizeof path);
    full_path(ns_root(), root, sizeof root);
    if (strcmp(root, "/") == 0)
        return ksnprintf(buf, n, "0::%s\n", path);
    /* the common part, segment by segment */
    size_t i = 0, last = 0;
    while (root[i] && path[i] && root[i] == path[i]) {
        if (root[i] == '/')
            last = i;
        i++;
    }
    if (!root[i] && (path[i] == '/' || !path[i]))
        last = i;                       /* the root is an ancestor (or the cgroup itself) */
    size_t o = 0;
    for (size_t k = last; root[k]; k++)
        if (root[k] == '/' && o + 4 < sizeof out) {
            memcpy(out + o, "/..", 3);
            o += 3;
        }
    const char *rest = path + last;
    if (o && strcmp(rest, "/") == 0)
        rest = "";                      /* (the tree's root, seen from below: "/..") */
    size_t rl = strlen(rest);
    if (o + rl + 1 < sizeof out) {
        memcpy(out + o, rest, rl);
        o += rl;
    }
    if (o == 0)
        out[o++] = '/';
    out[o] = 0;
    return ksnprintf(buf, n, "0::%s\n", out);
}

/* ---- the files ---- */

/* a generated text read at off */
static long text(const char *s, long len, uint64_t off, void *buf, uint64_t n)
{
    if (len < 0)
        return len;
    if (off >= (uint64_t)len)
        return 0;
    if (n > (uint64_t)len - off)
        n = (uint64_t)len - off;
    memcpy(buf, s + off, n);
    return (long)n;
}

/* what was written, as one word without the newline; -EINVAL: too long */
static int word(const void *buf, uint64_t n, char *w, size_t size)
{
    while (n && (((const char *)buf)[n - 1] == '\n' || ((const char *)buf)[n - 1] == ' '))
        n--;
    if (n >= size)
        return -EINVAL;
    memcpy(w, buf, n);
    w[n] = 0;
    return 0;
}

static int number(const char *w, int *out)
{
    int v = 0;
    if (!*w)
        return -EINVAL;
    for (; *w; w++) {
        if (*w < '0' || *w > '9' || v > 100000000)
            return -EINVAL;
        v = v * 10 + (*w - '0');
    }
    *out = v;
    return 0;
}

enum { F_PROCS, F_THREADS, F_CONTROLLERS, F_SUBTREE, F_EVENTS, F_TYPE, F_KILL, F_DEPTH,
       F_DESC, F_STAT, F_CPUSTAT, F_PIDS_MAX, F_PIDS_CURRENT, F_PIDS_PEAK, F_PIDS_EVENTS, F_CPU_MAX,
       F_CPU_WEIGHT, F_CPU_NICE, F_CPU_IDLE, F_CPU_BURST, F_PRES_CPU, F_PRES_MEM, F_PRES_IO, F_IO_MAX, F_IO_STAT,
       F_CPUS, F_CPUS_EFF, F_MEMS, F_MEMS_EFF, F_CPUS_PART, F_FREEZE,
       F_MEM /* + MEMCG_F_... */ };

static int pids_files(struct cgroup *cg, int on);
static int mem_files(struct cgroup *cg, int on);

static int cpu_files(struct cgroup *cg, int on);
static int io_files(struct cgroup *cg, int on);
static int cpuset_files(struct cgroup *cg, int on);
static int cpuset_write(struct cgroup *cg, int what, const char *w);
static int all_frozen(struct cgroup *cg);
static void freeze_set(struct cgroup *cg, int on);
static void frozen_tell(struct cgroup *c);
static long cpu_list(char *s, size_t size, uint64_t m);
static uint64_t cpus_eff(struct cgroup *c);
static int io_max(struct cgroup *cg, const char *w);
static long io_show(struct cgroup *cg, int stat, char *s, size_t size);

static const struct { const char *name; int bit; int (*files)(struct cgroup *, int); } ctls[] = {
    { "cpuset", C_CPUSET, cpuset_files },
    { "cpu", C_CPU, cpu_files },
    { "io", C_IO, io_files },
    { "pids", C_PIDS, pids_files },
    { "memory", C_MEM, mem_files },     /* (the last: left out where it is not built) */
};
enum { NCTLS = sizeof ctls / sizeof ctls[0] - !MEMCG };

/* the controllers cg may turn on for its children */
static int available(struct cgroup *cg)
{
    return cg == &root_cg ? C_CPUSET | C_CPU | C_IO | (MEMCG ? C_MEM : 0) | C_PIDS : cg->parent ? cg->parent->on : 0;
}

/* a controller turned on or off for cg's children: may it be? */
static int may_turn(struct cgroup *cg, int bit, int on)
{
    if (on) {
        if (!(available(cg) & bit))
            return -ENOENT;
        return cg != &root_cg && cg->tasks ? -EBUSY : 0;        /* (no internal processes) */
    }
    for (struct dentry *d = cg->dir->children; d; d = d->next)
        if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->cg && (d->inode->cg->on & bit))
            return -EBUSY;              /* (a child still has it) */
    return 0;
}

static int turn(struct cgroup *cg, int on, int (*files)(struct cgroup *, int))
{
    for (struct dentry *d = cg->dir->children; d; d = d->next)
        if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->cg && files(d->inode->cg, on) < 0) {
            for (d = cg->dir->children; on && d; d = d->next)   /* (all or none) */
                if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->cg)
                    files(d->inode->cg, 0);
            return -ENOMEM;
        }
    return 0;
}

/* "+pids -memory" (several words, as Linux takes them): all or none */
static int subtree_control(struct cgroup *cg, const char *w)
{
    int want = cg->on, r;
    while (*w) {
        while (*w == ' ')
            w++;
        if (!*w)
            break;
        const char *e = w;
        while (*e && *e != ' ')
            e++;
        if (*w != '+' && *w != '-')
            return -ENOENT;
        int i = 0;
        while (i < NCTLS && (strlen(ctls[i].name) != (size_t)(e - w - 1) || memcmp(w + 1, ctls[i].name, (size_t)(e - w - 1))))
            i++;
        if (i == NCTLS)
            return -ENOENT;             /* (a controller this kernel has not got) */
        want = *w == '+' ? want | ctls[i].bit : want & ~ctls[i].bit;
        w = e;
    }
    for (int i = 0; i < NCTLS; i++)
        if (((want ^ cg->on) & ctls[i].bit) && (r = may_turn(cg, ctls[i].bit, (want & ctls[i].bit) != 0)) < 0)
            return r;
    for (int i = 0; i < NCTLS; i++)
        if ((want ^ cg->on) & ctls[i].bit) {
            if ((r = turn(cg, (want & ctls[i].bit) != 0, ctls[i].files)) < 0)
                return r;
            cg->on ^= ctls[i].bit;
        }
    return 0;
}

/* the processes (or threads) in this cgroup itself, one per line */
static long list(struct cgroup *cg, int threads, char *s, size_t size)
{
    long len = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (!live(p) || cg_of(p) != cg || (!threads && p->pid != p->tgid))
            continue;
        if (len + 12 > (long)size)
            break;
        len += ksnprintf(s + len, size - (size_t)len, "%d\n", p->pid);
    }
    return len;
}

/* the cgroups below a cgroup's directory */
static int descendants(struct inode *dir)
{
    int n = 0;
    for (struct dentry *d = dir->children; d; d = d->next)
        if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->cg)
            n += 1 + descendants(d->inode);
    return n;
}

static long controllers(char *s, size_t size, int bits)
{
    long len = 0;
    for (int i = 0; i < NCTLS; i++)
        if (bits & ctls[i].bit)
            len += ksnprintf(s + len, size - (size_t)len, "%s%s", len ? " " : "", ctls[i].name);
    return len + ksnprintf(s + len, size - (size_t)len, "\n");
}

static long rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct cgroup *cg = ip->priv;
    if (!cg || cg->dead)
        return -ENODEV;
    char w[160];                       /* (io.max: "MAJ:MIN" and four rates) */
    if (MEMCG && ip->arg >= F_MEM) {
        char t[512];
        if (!cg->mem)
            return -ENODEV;
        if (!write)
            return text(t, memcg_show(cg->mem, (int)ip->arg - F_MEM, t, sizeof t), off, buf, n);
        int r = word(buf, n, w, sizeof w);
        if (r == 0)
            r = memcg_set(cg->mem, (int)ip->arg - F_MEM, w);
        return r < 0 ? r : (long)n;
    }
    if (write) {
        int r = word(buf, n, w, sizeof w), v;
        if (r < 0)
            return r;
        switch (ip->arg) {
        case F_PROCS:
            if ((r = number(w, &v)) < 0)
                return r;
            /* no internal processes: refused only where controllers are
               on for the children (subtree_control), as Linux's
               cgroup_migrate_vet_dst; a cgroup with children and none on
               may hold processes (systemd's test-cgroup-setup) */
            if (cg->on && cg != &root_cg)
                return -EBUSY;
            struct proc *p = v ? proc_find_user(v) : current;   /* (as the writer's pid namespace numbers it) */
            if (!p || !live(p))
                return -ESRCH;
            if ((r = may_move(cg_of(p), cg)) < 0)
                return r;
            r = move(p->tgid, cg);
            return r < 0 ? r : (long)n;
        case F_SUBTREE:                 /* "+pids -pids": the one here */
            r = subtree_control(cg, w);
            return r < 0 ? r : (long)n;
        case F_PIDS_MAX:
            if (strcmp(w, "max") == 0)
                v = -1;
            else if ((r = number(w, &v)) < 0)
                return r;
            cg->pids_max = v;
            return (long)n;
        case F_CPU_MAX:
            r = cg->cpu_files ? cpu_max(cg, w) : -ENODEV;
            return r < 0 ? r : (long)n;
        case F_CPU_WEIGHT:              /* 1 to 10000 */
            if ((r = number(w, &v)) < 0)
                return r;
            if (v < 1 || v > 10000)
                return -ERANGE;
            if (!cg->cpu_files)
                return -ENODEV;
            weight_set(cg, (uint32_t)v, cg->idle);
            return (long)n;
        case F_CPU_BURST:               /* microseconds, at most the quota */
            if ((r = number(w, &v)) < 0)
                return r;
            if (!cg->cpu_files)
                return -ENODEV;
            if (cg->quota && (uint64_t)v * 1000 > cg->quota)
                return -EINVAL;
            cg->burst = (uint64_t)v * 1000;
            if (cg->bank > cg->burst)
                cg->bank = cg->burst;
            return (long)n;
        case F_CPU_IDLE:                /* 0 or 1 */
            if ((r = number(w, &v)) < 0)
                return r;
            if (v > 1)
                return -EINVAL;
            if (!cg->cpu_files)
                return -ENODEV;
            weight_set(cg, cg->weight, v);
            return (long)n;
        case F_CPU_NICE: {              /* -20 to 19, as Linux's sched_prio_to_weight over 1024 */
            int neg = w[0] == '-';
            if ((r = number(w + neg, &v)) < 0)
                return r;
            v = neg ? -v : v;
            if (v < -20 || v > 19)
                return -ERANGE;
            if (!cg->cpu_files)
                return -ENODEV;
            weight_set(cg, nice_weight(v), cg->idle);
            return (long)n;
        }
        case F_KILL:
            if (strcmp(w, "1") != 0)
                return -ERANGE;
            for (int i = 0; i < proc_hi; i++)
                if (live(&procs[i]) && in_subtree(cg_of(&procs[i]), cg) && procs[i].mm)
                    signal_send(&procs[i], SIGKILL);
            return (long)n;
        case F_DEPTH:
        case F_DESC:
            return strcmp(w, "max") == 0 ? (long)n : -EOPNOTSUPP;  /* (no limits kept) */
        case F_PRES_CPU:
        case F_PRES_MEM:
        case F_PRES_IO:
            return -EOPNOTSUPP;         /* (a trigger goes by the open file: psi_trig_write) */
        case F_IO_MAX:
            r = cg->io_files ? io_max(cg, w) : -ENODEV;
            return r < 0 ? r : (long)n;
        case F_FREEZE:
            if (strcmp(w, "0") && strcmp(w, "1"))
                return -EINVAL;
            freeze_set(cg, w[0] == '1');
            return (long)n;
        case F_CPUS:
        case F_MEMS:
        case F_CPUS_PART:
            r = cpuset_write(cg, (int)ip->arg, w);
            return r < 0 ? r : (long)n;
        }
        return -EOPNOTSUPP;             /* (threads: no threaded cgroups; type: domain only) */
    }
    char s[2048];
    long len = 0;
    switch (ip->arg) {
    case F_PROCS:       len = list(cg, 0, s, sizeof s); break;
    case F_THREADS:     len = list(cg, 1, s, sizeof s); break;
    case F_CONTROLLERS: len = controllers(s, sizeof s, available(cg)); break;
    case F_SUBTREE:     len = controllers(s, sizeof s, cg->on); break;
    case F_PIDS_MAX:    len = cg->pids_max < 0 ? ksnprintf(s, sizeof s, "max\n") :
                              ksnprintf(s, sizeof s, "%d\n", cg->pids_max); break;
    case F_PIDS_CURRENT: len = ksnprintf(s, sizeof s, "%d\n", cg->subtree); break;
    case F_PIDS_PEAK:   len = ksnprintf(s, sizeof s, "%d\n", cg->pids_peak); break;
    case F_PIDS_EVENTS: len = ksnprintf(s, sizeof s, "max %d\n", cg->pids_hit); break;
    case F_CPU_MAX:     len = cg->quota ? ksnprintf(s, sizeof s, "%llu ", (unsigned long long)(cg->quota / 1000)) :
                              ksnprintf(s, sizeof s, "max ");
                        len += ksnprintf(s + len, sizeof s - (size_t)len, "%llu\n",
                                         (unsigned long long)(cg->period / 1000)); break;
    case F_CPU_WEIGHT:  len = ksnprintf(s, sizeof s, "%u\n", cg->weight); break;
    case F_IO_MAX:      len = io_show(cg, 0, s, sizeof s); break;
    case F_CPUS:        len = cpu_list(s, sizeof s, cg->cpus); break;
    case F_CPUS_EFF:    len = cpu_list(s, sizeof s, cpus_eff(cg)); break;
    case F_MEMS:        len = ksnprintf(s, sizeof s, cg->mems ? "0\n" : "\n"); break;
    case F_MEMS_EFF:    len = ksnprintf(s, sizeof s, "0\n"); break;
    case F_CPUS_PART:   len = ksnprintf(s, sizeof s, "member\n"); break;
    case F_IO_STAT:     len = io_show(cg, 1, s, sizeof s); break;
    case F_PRES_CPU:
    case F_PRES_MEM:
    case F_PRES_IO:     len = psi_show(cg == &root_cg ? 0 : &cg->psi, (int)ip->arg - F_PRES_CPU, s, sizeof s); break;
    case F_CPU_NICE:    len = ksnprintf(s, sizeof s, "%d\n", weight_nice(cg->weight)); break;
    case F_CPU_IDLE:    len = ksnprintf(s, sizeof s, "%d\n", cg->idle); break;
    case F_CPU_BURST:   len = ksnprintf(s, sizeof s, "%llu\n", (unsigned long long)(cg->burst / 1000)); break;
    case F_EVENTS:      len = ksnprintf(s, sizeof s, "populated %d\nfrozen %d\n", cg->subtree != 0, all_frozen(cg)); break;
    case F_FREEZE:      len = ksnprintf(s, sizeof s, "%d\n", cg->freeze); break;
    case F_TYPE:        len = ksnprintf(s, sizeof s, "domain\n"); break;
    case F_DEPTH:
    case F_DESC:        len = ksnprintf(s, sizeof s, "max\n"); break;
    case F_STAT:        len = ksnprintf(s, sizeof s, "nr_descendants %d\nnr_dying_descendants 0\n",
                                    descendants(cg->dir)); break;
    case F_CPUSTAT: {                   /* (systemd's CPU usage of a unit) */
        uint64_t us = cg->gone_user, sy = cg->gone_sys;
        for (int i = 0; i < proc_hi; i++) {
            struct proc *q = &procs[i];
            if (!live(q))
                continue;
            struct cgroup *c = cg_of(q);
            while (c && c != cg)
                c = c->parent;
            if (!c)
                continue;
            uint64_t u, k;
            thread_times(q, &u, &k);
            us += u;
            sy += k;
        }
        len = ksnprintf(s, sizeof s, "usage_usec %llu\nuser_usec %llu\nsystem_usec %llu\n",
                        (unsigned long long)((us + sy) / 1000), (unsigned long long)(us / 1000),
                        (unsigned long long)(sy / 1000));
        if (cg->cpu_files) {
            uint64_t now = clock_ns();
            if (cg->quota)
                cpu_roll(cg, now);
            len += ksnprintf(s + len, sizeof s - (size_t)len, "nr_periods %llu\nnr_throttled %llu\nthrottled_usec %llu\n",
                             (unsigned long long)cg->nr_periods, (unsigned long long)cg->nr_throttled,
                             (unsigned long long)((cg->throttled_ns + (cg->throttled_at ? now - cg->throttled_at : 0)) / 1000));
            len += ksnprintf(s + len, sizeof s - (size_t)len, "nr_bursts %llu\nburst_usec %llu\n",
                             (unsigned long long)cg->nr_bursts, (unsigned long long)(cg->burst_ns / 1000));
        }
        break;
    }
    default:            return -EINVAL;
    }
    return text(s, len, off, buf, n);
}

static void file_gone(struct inode *ip)
{
    struct cgroup *cg = ip->priv;
    ip->priv = 0;
    if (cg && cg->procs == ip)
        cg->procs = 0;
    if (cg && cg->events == ip)
        cg->events = 0;
    if (cg && cg->pids_events == ip)
        cg->pids_events = 0;
    if (cg && cg->mem && ip->arg == F_MEM + MEMCG_F_EVENTS)
        memcg_events(cg->mem, 0);
    if (cg)
        put(cg);
}

static const struct { const char *name; int what; int mode; int root; } files[] = {
    { "cgroup.procs", F_PROCS, 0644, 1 },
    { "cgroup.threads", F_THREADS, 0644, 1 },
    { "cgroup.controllers", F_CONTROLLERS, 0444, 1 },
    { "cgroup.subtree_control", F_SUBTREE, 0644, 1 },
    { "cgroup.max.depth", F_DEPTH, 0644, 1 },
    { "cgroup.max.descendants", F_DESC, 0644, 1 },
    { "cgroup.stat", F_STAT, 0444, 1 },
    { "cpu.stat", F_CPUSTAT, 0444, 1 },
    { "cgroup.events", F_EVENTS, 0444, 0 },
    { "cgroup.type", F_TYPE, 0644, 0 },
    { "cgroup.kill", F_KILL, 0200, 0 },
    { "cgroup.freeze", F_FREEZE, 0644, 0 },
    { "cpu.pressure", F_PRES_CPU, 0644, 1 },    /* (the root's: the machine's, as /proc/pressure) */
    { "memory.pressure", F_PRES_MEM, 0644, 1 },
    { "io.pressure", F_PRES_IO, 0644, 1 },
};

static const struct { const char *name; int what; int mode; } pfiles[] = {
    { "pids.max", F_PIDS_MAX, 0644 },
    { "pids.current", F_PIDS_CURRENT, 0444 },
    { "pids.peak", F_PIDS_PEAK, 0444 },
    { "pids.events", F_PIDS_EVENTS, 0444 },
};

int cgroup_pressure_file(struct inode *ip, int *res, struct psi **ps, struct cgroup **hold)
{
    if (!ip || ip->rw != rw || ip->arg < F_PRES_CPU || ip->arg > F_PRES_IO || !ip->priv)
        return 0;
    struct cgroup *cg = ip->priv;
    if (res)
        *res = (int)ip->arg - F_PRES_CPU;
    if (ps)
        *ps = cg == &root_cg ? 0 : &cg->psi;
    if (hold)
        *hold = cg == &root_cg ? 0 : cgroup_hold(cg);
    return 1;
}

int cgroup_gone(struct cgroup *cg)
{
    return cg && cg->dead;
}

static struct inode *add_file(struct cgroup *cg, const char *name, int what, int mode)
{
    struct inode *ip = fs_kernel_file(cg->dir, name, S_IFREG | (uint32_t)mode);
    if (!ip)
        return 0;
    ip->uid = cg->dir->uid;
    ip->gid = cg->dir->gid;
    ip->rw = rw;
    ip->arg = what;
    ip->priv = cg;
    ip->gone = file_gone;
    cg->refs++;
    return ip;
}

static int add_files(struct cgroup *cg, int is_root)
{
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        if (is_root && !files[i].root)
            continue;
        struct inode *ip = add_file(cg, files[i].name, files[i].what, files[i].mode);
        if (!ip)
            return -ENOMEM;
        if (files[i].what == F_EVENTS)
            cg->events = ip;
        if (files[i].what == F_PROCS)
            cg->procs = ip;
    }
    if (is_root && (!add_file(cg, "cpuset.cpus.effective", F_CPUS_EFF, 0444) ||
                    !add_file(cg, "cpuset.mems.effective", F_MEMS_EFF, 0444)))
        return -ENOMEM;
    return 0;
}

/* the pids controller's files in cg, made (on) or taken away; a limit
   set before goes with them (as Linux's: the controller's state is new
   each time it is turned on) */
static struct inode *add_file(struct cgroup *cg, const char *name, int what, int mode);

/* ---- the freezer: cgroup.freeze ----

   As Linux's cgroup v2 freezer: each thread of a frozen cgroup (or one
   under it) stops on its way to user mode, a sleep it was in ended and
   its call to run again once it thaws, as a job-control stop does but
   told to no one (no SIGCHLD, no wait status); only SIGKILL gets through.
   cgroup.events' frozen is 1 once every thread there has stopped. */

static int frozen_eff(struct cgroup *c)
{
    for (; c; c = c->parent)
        if (c->freeze)
            return 1;
    return 0;
}

static int all_frozen(struct cgroup *cg)
{
    if (!frozen_eff(cg))
        return 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (live(p) && p->mm && in_subtree(cg_of(p), cg) && !p->frozen)
            return 0;
    }
    return 1;
}

/* cgroup.events told where frozen changed: c and those above it */
static void frozen_tell(struct cgroup *c)
{
    for (; c && c != &root_cg; c = c->parent) {
        int f = all_frozen(c);
        if (f != c->frozen_told) {
            c->frozen_told = f;
            if (c->events)
                fsn_inode(c->events, FSN_MODIFY);
        }
    }
}

static void freeze_kick(struct proc *p)
{
    if (!p->mm || p->frozen)
        return;
    p->freeze_kick = 1;
    if (p->state == P_SLEEPING && !p->killable)
        proc_wake_sleeper(p);           /* (its sleep ends: EINTR, the call runs again) */
    for (int i = 0; i < ncpu && i < 64; i++)
        if (cpus[i].cur == p)
            cpus[i].need_resched = 1;   /* (in user mode: it stops at that CPU's next tick) */
}

static void freeze_set(struct cgroup *cg, int on)
{
    if (on == cg->freeze)
        return;
    cg->freeze = on;
    cgroup_freezing += on ? 1 : -1;
    if (on) {
        for (int i = 0; i < proc_hi; i++)
            if (live(&procs[i]) && in_subtree(cg_of(&procs[i]), cg))
                freeze_kick(&procs[i]);
    } else {
        wakeup(&freeze_chan);
    }
    frozen_tell(cg);                    /* (an empty one is frozen at once) */
}

void cgroup_freeze_wait(struct trapframe *tf)
{
    struct proc *p = current;
    int kicked = p->freeze_kick;
    p->freeze_kick = 0;
    /* the freeze broke the call: it runs again after, or at once when the
       cgroup was thawed before this thread got here (the EINTR went out
       to the program before: Linux's freezer never fails a call) */
    if ((kicked || frozen_eff(cg_of(p))) && tf_in_syscall(tf) && (long)tf_ret(tf) == -EINTR && !signal_pending(p))
        tf_syscall_again(tf, p->sys_nr);
    if (!p->mm || !frozen_eff(cg_of(p)))
        return;
    p->frozen = 1;
    frozen_tell(cg_of(p));
    while (frozen_eff(cg_of(p)) && !(p->sig_pending & SIGBIT(SIGKILL)))
        sleep_killable(&freeze_chan);
    p->frozen = 0;
    frozen_tell(cg_of(p));
}

/* ---- cpuset: cpuset.cpus (and .mems, of the one node there is) ----

   A cgroup's effective CPUs: those it names that its parent has, or the
   parent's when it names none or none of them are left (cgroup v2's
   rule). A thread runs on what it asked for (sched_setaffinity) that its
   cgroup has, or all its cgroup has if that leaves none, as Linux's. The
   first 64 CPUs, as affinity has them. No partitions (cpuset.cpus.partition
   stays "member"): no CPU is taken from the others' scheduling. */
static uint64_t online_cpus(void)
{
    return ncpu >= 64 ? ~0ULL : (1ULL << ncpu) - 1;
}

static uint64_t cpus_eff(struct cgroup *c)
{
    if (!c || c == &root_cg)
        return online_cpus();
    uint64_t pe = cpus_eff(c->parent), m = c->cpuset_files ? c->cpus & pe : 0;
    return m ? m : pe;
}

uint64_t cgroup_cpus(struct proc *p)
{
    return cpus_eff(cg_of(p));
}

void cgroup_cpus_apply(struct proc *p)
{
    uint64_t on = online_cpus(), eff = cgroup_cpus(p), u = p->cpus_user ? p->cpus_user : on;
    uint64_t m = u & eff ? u & eff : eff;
    p->cpus_allowed = m == on ? 0 : m;
    for (int i = 0; i < ncpu && i < 64; i++)
        if (cpus[i].cur == p && !(m >> i & 1))
            cpus[i].need_resched = 1;   /* (it moves at that CPU's next tick) */
}

static void cpus_reapply(struct cgroup *top)
{
    for (int i = 0; i < proc_hi; i++)
        if (live(&procs[i]) && in_subtree(cg_of(&procs[i]), top))
            cgroup_cpus_apply(&procs[i]);
}

/* "0-3,5": 0, or -EINVAL */
static int cpu_parse(const char *w, uint64_t *out)
{
    uint64_t m = 0;
    while (*w) {
        unsigned a = 0, b;
        const char *s = w;
        for (; *w >= '0' && *w <= '9' && a < 4096; w++)
            a = a * 10 + (unsigned)(*w - '0');
        if (w == s)
            return -EINVAL;
        b = a;
        if (*w == '-') {
            s = ++w;
            for (b = 0; *w >= '0' && *w <= '9' && b < 4096; w++)
                b = b * 10 + (unsigned)(*w - '0');
            if (w == s || b < a)
                return -EINVAL;
        }
        if (b >= 64)
            return -EINVAL;
        for (unsigned i = a; i <= b; i++)
            m |= 1ULL << i;
        if (*w == ',')
            w++;
        else if (*w)
            return -EINVAL;
    }
    *out = m;
    return 0;
}

static long cpu_list(char *s, size_t size, uint64_t m)
{
    long len = 0;
    for (int i = 0; i < 64 && (size_t)len < size; i++) {
        if (!(m >> i & 1))
            continue;
        int j = i;
        while (j + 1 < 64 && (m >> (j + 1) & 1))
            j++;
        len += j > i ? ksnprintf(s + len, size - (size_t)len, "%s%d-%d", len ? "," : "", i, j)
                     : ksnprintf(s + len, size - (size_t)len, "%s%d", len ? "," : "", i);
        i = j;
    }
    if ((size_t)len < size)
        len += ksnprintf(s + len, size - (size_t)len, "\n");
    return (size_t)len < size ? len : (long)size;
}

static int cpuset_write(struct cgroup *cg, int what, const char *w)
{
    if (!cg->cpuset_files)
        return -ENODEV;
    if (what == F_CPUS_PART)
        return strcmp(w, "member") == 0 ? 0 : -EOPNOTSUPP;     /* (no partitions) */
    uint64_t m;
    int r = cpu_parse(w, &m);
    if (r < 0)
        return r;
    if (what == F_MEMS) {
        if (m & ~1ULL)
            return -EINVAL;             /* (node 0 alone is there) */
        cg->mems = m != 0;
        return 0;
    }
    if (m & ~online_cpus())
        return -EINVAL;                 /* (a CPU that is not there) */
    cg->cpus = m;
    cpus_reapply(cg);
    return 0;
}

static int cpuset_files(struct cgroup *cg, int on)
{
    if (on == cg->cpuset_files)
        return 0;
    static const struct { const char *name; int what; int mode; } cf[] = {
        { "cpuset.cpus", F_CPUS, 0644 }, { "cpuset.cpus.effective", F_CPUS_EFF, 0444 },
        { "cpuset.mems", F_MEMS, 0644 }, { "cpuset.mems.effective", F_MEMS_EFF, 0444 },
        { "cpuset.cpus.partition", F_CPUS_PART, 0644 },
    };
    if (on) {
        cg->cpus = 0;
        cg->mems = 0;
        for (unsigned i = 0; i < sizeof cf / sizeof *cf; i++)
            if (!add_file(cg, cf[i].name, cf[i].what, cf[i].mode))
                on = 0;
        if (on) {
            cg->cpuset_files = 1;
            return 0;
        }
    }
    cred_kernel(1);
    for (unsigned i = 0; i < sizeof cf / sizeof *cf; i++)
        fs_unlink(fs_ipath(cg->dir), cf[i].name);
    cred_kernel(0);
    int was = cg->cpuset_files;
    cg->cpuset_files = 0;
    cg->cpus = 0;
    if (was)
        cpus_reapply(cg);
    return on ? 0 : -ENOMEM;
}

/* ---- io: io.max (bytes and operations a second, by disk) and io.stat ----

   Each whole disk's I/O is counted in the cgroup of the process that
   asks for it and those above it that have the controller (blk_io); one
   with a limit on that disk holds the asker there, before the transfer,
   until its budget allows it: each transfer moves the time the budget is
   spent up to by its bytes (or by one operation) at that rate, from no
   earlier than a tenth of a second ago (so much may come at once). The
   block cache's reads ahead and writes are counted where they are made,
   as on Linux without writeback cgroups. No io.weight: the disk is not
   shared by weight (an absent file, not a promise). */
#define IO_DEVS 8
#define IO_BURST 100000000ULL           /* ns */
enum { IO_RBPS, IO_WBPS, IO_RIOPS, IO_WIOPS, IO_LIMITS };

struct iodev {
    uint32_t rdev;                      /* 0: a free slot */
    uint64_t lim[IO_LIMITS];            /* 0: max */
    uint64_t next[IO_LIMITS];           /* ns: what was let through spends the budget up to then */
    uint64_t bytes[2], ios[2];          /* io.stat: read, written */
};

int cgroup_io_on;                       /* cgroups with io.max/io.stat: none, nothing to count */

static struct iodev *io_dev(struct cgroup *c, uint32_t rdev, int make)
{
    if (!c->io) {
        if (!make || !(c->io = kzalloc(IO_DEVS * sizeof *c->io)))
            return 0;
    }
    struct iodev *free = 0;
    for (int i = 0; i < IO_DEVS; i++) {
        if (c->io[i].rdev == rdev)
            return &c->io[i];
        if (!c->io[i].rdev && !free)
            free = &c->io[i];
    }
    if (!make || !free)
        return 0;                       /* (more disks than slots: the rest not counted) */
    memset(free, 0, sizeof *free);
    free->rdev = rdev;
    return free;
}

/* blk_io's, before a transfer of bytes to or from the whole disk rdev:
   counted, and held while a limit says so (asleep, uninterruptibly: the
   transfer is under way, as Linux's throttled bio) */
void cgroup_io(uint32_t rdev, uint64_t bytes, int write)
{
    struct proc *p = current;
    if (!p || !p->cg)
        return;
    uint64_t now = clock_ns(), until = now;
    for (struct cgroup *c = p->cg; c; c = c->parent) {
        if (!c->io_files)
            continue;
        struct iodev *d = io_dev(c, rdev, 1);
        if (!d)
            continue;
        d->bytes[write] += bytes;
        d->ios[write]++;
        for (int k = write ? IO_WBPS : IO_RBPS; k < IO_LIMITS; k += 2) {
            if (!d->lim[k])
                continue;
            uint64_t amount = k < IO_RIOPS ? bytes : 1;
            if (d->next[k] + IO_BURST < now)
                d->next[k] = now - IO_BURST;
            d->next[k] += amount * 1000000000ULL / d->lim[k];
            if (d->next[k] > until)
                until = d->next[k];
        }
    }
    while (until > now + 1000000) {     /* (a millisecond or less: let through) */
        uint64_t left = until - now;    /* (the clock read once: a CPU held up for long between two reads had it wrap, a sleep for ever) */
        sleep_nointr_until(&cgroup_io_on, ticks + (left + 1000000000ULL / HZ - 1) / (1000000000ULL / HZ));
        now = clock_ns();
    }
}

static const char *const io_keys[IO_LIMITS] = { "rbps", "wbps", "riops", "wiops" };

/* "MAJ:MIN rbps=N wbps=max riops=N wiops=N" (any of them; what is not named stays) */
static int io_max(struct cgroup *cg, const char *w)
{
    uint64_t maj = 0, min = 0;
    const char *b = w;
    for (; *w >= '0' && *w <= '9'; w++)
        maj = maj * 10 + (uint64_t)(*w - '0');
    if (w == b || *w++ != ':')
        return -EINVAL;
    b = w;
    for (; *w >= '0' && *w <= '9'; w++)
        min = min * 10 + (uint64_t)(*w - '0');
    if (w == b || maj > 4095 || min > 255)
        return -EINVAL;
    uint32_t rdev = (uint32_t)(maj << 8 | min);
    struct blkdev *disk = blk_find(rdev);
    if (!disk || disk->disk != disk)
        return -ENODEV;                 /* (whole disks only, as Linux) */
    uint64_t v[IO_LIMITS];
    int set[IO_LIMITS] = { 0 };
    while (*w) {
        if (*w == ' ') {
            w++;
            continue;
        }
        int k;
        for (k = 0; k < IO_LIMITS; k++) {
            size_t n = strlen(io_keys[k]);
            if (!memcmp(w, io_keys[k], n) && w[n] == '=') {
                w += n + 1;
                break;
            }
        }
        if (k == IO_LIMITS)
            return -EINVAL;
        if (!memcmp(w, "max", 3) && (!w[3] || w[3] == ' ')) {
            v[k] = 0;
            w += 3;
        } else {
            b = w;
            for (v[k] = 0; *w >= '0' && *w <= '9'; w++)
                if ((v[k] = v[k] * 10 + (uint64_t)(*w - '0')) > (1ULL << 50))
                    return -EINVAL;
            if (w == b || !v[k] || (*w && *w != ' '))
                return -EINVAL;
        }
        set[k] = 1;
    }
    struct iodev *d = io_dev(cg, rdev, 1);
    if (!d)
        return -ENOSPC;
    for (int k = 0; k < IO_LIMITS; k++)
        if (set[k]) {
            d->lim[k] = v[k];
            d->next[k] = 0;
        }
    wakeup(&cgroup_io_on);
    return 0;
}

static long io_show(struct cgroup *cg, int stat, char *s, size_t size)
{
    long len = 0;
    for (int i = 0; cg->io && i < IO_DEVS && (size_t)len < size; i++) {
        struct iodev *d = &cg->io[i];
        if (!d->rdev)
            continue;
        if (stat) {
            if (d->ios[0] || d->ios[1])
                len += ksnprintf(s + len, size - (size_t)len, "%u:%u rbytes=%llu wbytes=%llu rios=%llu wios=%llu dbytes=0 dios=0\n",
                                 d->rdev >> 8, d->rdev & 255, (unsigned long long)d->bytes[0], (unsigned long long)d->bytes[1],
                                 (unsigned long long)d->ios[0], (unsigned long long)d->ios[1]);
            continue;
        }
        if (!(d->lim[0] | d->lim[1] | d->lim[2] | d->lim[3]))
            continue;
        len += ksnprintf(s + len, size - (size_t)len, "%u:%u", d->rdev >> 8, d->rdev & 255);
        for (int k = 0; k < IO_LIMITS && (size_t)len < size; k++)
            len += d->lim[k] ? ksnprintf(s + len, size - (size_t)len, " %s=%llu", io_keys[k], (unsigned long long)d->lim[k])
                             : ksnprintf(s + len, size - (size_t)len, " %s=max", io_keys[k]);
        if ((size_t)len < size)
            len += ksnprintf(s + len, size - (size_t)len, "\n");
    }
    return (size_t)len < size ? len : (long)size;
}

static int io_files(struct cgroup *cg, int on)
{
    if (on == cg->io_files)
        return 0;
    if (on) {
        if (!add_file(cg, "io.max", F_IO_MAX, 0644) || !add_file(cg, "io.stat", F_IO_STAT, 0444)) {
            cred_kernel(1);
            fs_unlink(fs_ipath(cg->dir), "io.max");
            cred_kernel(0);
            return -ENOMEM;
        }
        cgroup_io_on++;
    } else {
        cred_kernel(1);
        fs_unlink(fs_ipath(cg->dir), "io.max");
        fs_unlink(fs_ipath(cg->dir), "io.stat");
        cred_kernel(0);
        kfree(cg->io);
        cg->io = 0;
        cgroup_io_on--;
        wakeup(&cgroup_io_on);
    }
    cg->io_files = on;
    return 0;
}

static int pids_files(struct cgroup *cg, int on)
{
    if (on == cg->pids_files)
        return 0;
    if (on) {
        cg->pids_max = -1;
        for (unsigned i = 0; i < sizeof pfiles / sizeof pfiles[0]; i++) {
            struct inode *ip = add_file(cg, pfiles[i].name, pfiles[i].what, pfiles[i].mode);
            if (!ip)
                return -ENOMEM;
            if (pfiles[i].what == F_PIDS_EVENTS)
                cg->pids_events = ip;
        }
    } else {
        cred_kernel(1);
        for (unsigned i = 0; i < sizeof pfiles / sizeof pfiles[0]; i++)
            fs_unlink(fs_ipath(cg->dir), pfiles[i].name);
        cred_kernel(0);
        cg->pids_events = 0;
    }
    cg->pids_files = on;
    return 0;
}

static void cpu_unlink(struct cgroup *cg)
{
    cred_kernel(1);
    fs_unlink(fs_ipath(cg->dir), "cpu.max");
    fs_unlink(fs_ipath(cg->dir), "cpu.weight");
    fs_unlink(fs_ipath(cg->dir), "cpu.weight.nice");
    fs_unlink(fs_ipath(cg->dir), "cpu.idle");
    fs_unlink(fs_ipath(cg->dir), "cpu.max.burst");
    cred_kernel(0);
}

/* the cpu controller's: cpu.max, cpu.weight, cpu.weight.nice and cpu.idle (its
   statistics are in cpu.stat) */
static int cpu_files(struct cgroup *cg, int on)
{
    if (on == cg->cpu_files)
        return 0;
    if (on) {
        cg->nr_periods = cg->nr_throttled = cg->throttled_ns = 0;
        cg->nr_bursts = cg->burst_ns = cg->burst = cg->bank = 0;
        cg->period = 100000000;
        cg->weight = 100;
        cg->idle = 0;
        cg->wused = 0;
        cg->w_at = w_clock();
        if (!add_file(cg, "cpu.max", F_CPU_MAX, 0644) || !add_file(cg, "cpu.weight", F_CPU_WEIGHT, 0644) ||
            !add_file(cg, "cpu.weight.nice", F_CPU_NICE, 0644) || !add_file(cg, "cpu.idle", F_CPU_IDLE, 0644) ||
            !add_file(cg, "cpu.max.burst", F_CPU_BURST, 0644)) {
            cpu_unlink(cg);
            return -ENOMEM;
        }
    } else {
        cpu_set(cg, 0, cg->period);
        weight_set(cg, 100, 0);
        cpu_unlink(cg);
    }
    cg->cpu_files = on;
    return 0;
}

/* the memory controller's, the same way */
static int mem_files(struct cgroup *cg, int on)
{
    static const struct { const char *name; int what; int mode; } mfiles[] = {
        { "memory.current", MEMCG_F_CURRENT, 0444 }, { "memory.peak", MEMCG_F_PEAK, 0444 },
        { "memory.max", MEMCG_F_MAX, 0644 },         { "memory.events", MEMCG_F_EVENTS, 0444 },
        { "memory.stat", MEMCG_F_STAT, 0444 },       { "memory.oom.group", MEMCG_F_GROUP, 0644 },
        { "memory.high", MEMCG_F_HIGH, 0644 },       { "memory.low", MEMCG_F_LOW, 0644 },
        { "memory.min", MEMCG_F_MIN, 0644 },         { "memory.reclaim", MEMCG_F_RECLAIM, 0200 },
        { "memory.swap.current", MEMCG_F_SWAP_CURRENT, 0444 }, { "memory.swap.peak", MEMCG_F_SWAP_PEAK, 0444 },
        { "memory.swap.max", MEMCG_F_SWAP_MAX, 0644 },         { "memory.swap.events", MEMCG_F_SWAP_EVENTS, 0444 },
    };
    if (!MEMCG || on == (cg->mem != 0))
        return 0;
    if (on) {
        struct memcg *up = 0;
        for (struct cgroup *c = cg->parent; c && !up; c = c->parent)
            up = c->mem;
        if (!(cg->mem = memcg_new(cg, up)))
            return -ENOMEM;
        for (unsigned i = 0; i < sizeof mfiles / sizeof mfiles[0]; i++) {
            struct inode *ip = add_file(cg, mfiles[i].name, F_MEM + mfiles[i].what, mfiles[i].mode);
            if (!ip) {
                mem_files(cg, 0);
                return -ENOMEM;
            }
            if (mfiles[i].what == MEMCG_F_EVENTS)
                memcg_events(cg->mem, ip);
        }
        return 0;
    }
    struct memcg *m = cg->mem;
    cred_kernel(1);
    for (unsigned i = 0; i < sizeof mfiles / sizeof mfiles[0]; i++)
        fs_unlink(fs_ipath(cg->dir), mfiles[i].name);
    cred_kernel(0);
    cg->mem = 0;
    memcg_offline(m);
    return 0;
}

/* the control files out of a cgroup's directory (kept by open descriptors
   until they close, saying nothing more) */
static void drop_files(struct cgroup *cg)
{
    cred_kernel(1);
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++)
        fs_unlink(fs_ipath(cg->dir), files[i].name);
    cred_kernel(0);
    cg->events = 0;
    cpu_files(cg, 0);
    pids_files(cg, 0);
    mem_files(cg, 0);
    io_files(cg, 0);
    cpuset_files(cg, 0);
}

/* mkdir in the hierarchy: dir is its parent cgroup's directory, ip the new
   one (already in dir) */
int cgroup_mkdir(struct inode *dir, struct inode *ip)
{
    struct cgroup *parent = dir->cg;
    if (parent->dead)
        return -ENOENT;
    struct cgroup *cg = kzalloc(sizeof *cg);
    if (!cg)
        return -ENOMEM;
    cg->parent = cgroup_hold(parent);
    cg->dir = ip;
    ip->pins++;
    cg->refs = 1;
    cg->pids_max = -1;
    if (add_files(cg, 0) < 0 || ((parent->on & C_PIDS) && pids_files(cg, 1) < 0) ||
        ((parent->on & C_MEM) && mem_files(cg, 1) < 0) || ((parent->on & C_CPU) && cpu_files(cg, 1) < 0) ||
        ((parent->on & C_IO) && io_files(cg, 1) < 0) || ((parent->on & C_CPUSET) && cpuset_files(cg, 1) < 0)) {
        cg->dead = 1;
        drop_files(cg);
        put(cg);
        return -ENOMEM;
    }
    ip->cg = cg;
    parent->children++;
    return 0;
}

/* rmdir of a cgroup: only an empty one (no processes, no child cgroups) */
int cgroup_rmdir(struct inode *ip)
{
    struct cgroup *cg = ip->cg;
    if (cg->subtree || cg->children)
        return -EBUSY;
    for (struct dentry *d = ip->children; d; d = d->next)
        if ((d->inode->mode & S_IFMT) == S_IFDIR)
            return -EBUSY;
    cg->dead = 1;
    drop_files(cg);                     /* (nothing else can be in it: fs_create refuses) */
    cg->parent->children--;
    ip->cg = 0;
    put(cg);
    return 0;
}

/* the hierarchy's root, made at boot; mounting cgroup2 shows it */
struct inode *cgroup_root(void)
{
    if (!root_cg.dir) {
        struct inode *r = fs_instance();
        if (!r)
            panic("cgroup: out of memory");
        r->mode = S_IFDIR | 0755;
        root_cg.dir = r;
        root_cg.refs = 1;
        if (add_files(&root_cg, 1) < 0)
            panic("cgroup: out of memory");
        r->cg = &root_cg;
    }
    return root_cg.dir;
}
