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
    int pids_on;                        /* pids in its cgroup.subtree_control */
    int pids_files;                     /* its own pids.* files there (the parent's pids_on) */
    int pids_max;                       /* -1: max */
    int pids_peak;
    int pids_hit;                       /* forks refused at its limit (pids.events) */
    struct inode *pids_events;
    int mem_on;                         /* memory in its cgroup.subtree_control */
    struct memcg *mem;                  /* its own memory controller (the parent's mem_on; memcg.c) */
    struct cgdev *devs;                 /* its device programs (bpfdev.c) */
    uint64_t gone_user, gone_sys;       /* ns of threads that exited in it and below (cpu.stat) */
};

static struct cgroup root_cg;

static struct cgroup *cg_of(struct proc *p)
{
    return p->cg ? p->cg : &root_cg;
}

static void put(struct cgroup *cg)
{
    if (--cg->refs == 0 && cg != &root_cg) {
        cgdev_drop(cg->devs);
        kfree(cg);
    }
}

struct cgroup *cgroup_current(void) { return cg_of(current); }
struct cgroup *cgroup_parent(struct cgroup *cg) { return cg->parent; }

#ifdef CONFIG_MEMCG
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
#endif
struct cgdev **cgroup_devs(struct cgroup *cg) { return &cg->devs; }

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

/* ---- the processes ---- */

/* p into cg (out of the one it was counted in, if any: the kernel's own
   first processes were never counted, being made, not forked) */
static void attach(struct proc *p, struct cgroup *cg)
{
    if (p->cg_in) {
        struct cgroup *old = cg_of(p);
        if (old == cg)
            return;
        count(old, -1);
        put(old);
    }
    p->cg = cg == &root_cg ? 0 : cg;
    cg->refs++;
    count(cg, 1);
    p->cg_in = 1;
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
    memcg_forget(p);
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
    if ((cg->pids_on || cg->mem_on) && cg != &root_cg)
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
       F_DESC, F_STAT, F_CPUSTAT, F_PIDS_MAX, F_PIDS_CURRENT, F_PIDS_PEAK, F_PIDS_EVENTS,
       F_MEM /* + MEMCG_F_... */ };

static int pids_files(struct cgroup *cg, int on);
static int mem_files(struct cgroup *cg, int on);

static int pids_available(struct cgroup *cg)
{
    return cg == &root_cg || (cg->parent && cg->parent->pids_on);
}

static int mem_available(struct cgroup *cg)
{
#ifdef CONFIG_MEMCG
    return cg == &root_cg || (cg->parent && cg->parent->mem_on);
#else
    (void)cg;
    return 0;
#endif
}

/* a controller turned on or off for cg's children: may it be? */
static int may_turn(struct cgroup *cg, int on, int available, int pids)
{
    if (on) {
        if (!available)
            return -ENOENT;
        return cg != &root_cg && cg->tasks ? -EBUSY : 0;        /* (no internal processes) */
    }
    for (struct dentry *d = cg->dir->children; d; d = d->next)
        if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->cg &&
            (pids ? d->inode->cg->pids_on : d->inode->cg->mem_on))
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
    int pids = cg->pids_on, mem = cg->mem_on, r;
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
        if (e - w == 5 && memcmp(w + 1, "pids", 4) == 0)
            pids = *w == '+';
#ifdef CONFIG_MEMCG
        else if (e - w == 7 && memcmp(w + 1, "memory", 6) == 0)
            mem = *w == '+';
#endif
        else
            return -ENOENT;             /* (a controller this kernel has not got) */
        w = e;
    }
    if ((pids != cg->pids_on && (r = may_turn(cg, pids, pids_available(cg), 1)) < 0) ||
        (mem != cg->mem_on && (r = may_turn(cg, mem, mem_available(cg), 0)) < 0))
        return r;
    if (pids != cg->pids_on) {
        if ((r = turn(cg, pids, pids_files)) < 0)
            return r;
        cg->pids_on = pids;
    }
    if (mem != cg->mem_on) {
        if ((r = turn(cg, mem, mem_files)) < 0)
            return r;
        cg->mem_on = mem;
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

static long controllers(char *s, size_t size, int mem, int pids)
{
    return ksnprintf(s, size, "%s%s%s\n", mem ? "memory" : "", mem && pids ? " " : "", pids ? "pids" : "");
}

static long rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct cgroup *cg = ip->priv;
    if (!cg || cg->dead)
        return -ENODEV;
    char w[64];
#ifdef CONFIG_MEMCG
    if (ip->arg >= F_MEM) {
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
#endif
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
            if ((cg->pids_on || cg->mem_on) && cg != &root_cg)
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
        }
        return -EOPNOTSUPP;             /* (threads: no threaded cgroups; type: domain only) */
    }
    char s[2048];
    long len = 0;
    switch (ip->arg) {
    case F_PROCS:       len = list(cg, 0, s, sizeof s); break;
    case F_THREADS:     len = list(cg, 1, s, sizeof s); break;
    case F_CONTROLLERS: len = controllers(s, sizeof s, mem_available(cg), pids_available(cg)); break;
    case F_SUBTREE:     len = controllers(s, sizeof s, cg->mem_on, cg->pids_on); break;
    case F_PIDS_MAX:    len = cg->pids_max < 0 ? ksnprintf(s, sizeof s, "max\n") :
                              ksnprintf(s, sizeof s, "%d\n", cg->pids_max); break;
    case F_PIDS_CURRENT: len = ksnprintf(s, sizeof s, "%d\n", cg->subtree); break;
    case F_PIDS_PEAK:   len = ksnprintf(s, sizeof s, "%d\n", cg->pids_peak); break;
    case F_PIDS_EVENTS: len = ksnprintf(s, sizeof s, "max %d\n", cg->pids_hit); break;
    case F_EVENTS:      len = ksnprintf(s, sizeof s, "populated %d\nfrozen 0\n", cg->subtree != 0); break;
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
#ifdef CONFIG_MEMCG
    if (cg && cg->mem && ip->arg == F_MEM + MEMCG_F_EVENTS)
        memcg_events(cg->mem, 0);
#endif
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
};

static const struct { const char *name; int what; int mode; } pfiles[] = {
    { "pids.max", F_PIDS_MAX, 0644 },
    { "pids.current", F_PIDS_CURRENT, 0444 },
    { "pids.peak", F_PIDS_PEAK, 0444 },
    { "pids.events", F_PIDS_EVENTS, 0444 },
};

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
    return 0;
}

/* the pids controller's files in cg, made (on) or taken away; a limit
   set before goes with them (as Linux's: the controller's state is new
   each time it is turned on) */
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

/* the memory controller's, the same way */
static int mem_files(struct cgroup *cg, int on)
{
#ifdef CONFIG_MEMCG
    static const struct { const char *name; int what; int mode; } mfiles[] = {
        { "memory.current", MEMCG_F_CURRENT, 0444 }, { "memory.peak", MEMCG_F_PEAK, 0444 },
        { "memory.max", MEMCG_F_MAX, 0644 },         { "memory.events", MEMCG_F_EVENTS, 0444 },
        { "memory.stat", MEMCG_F_STAT, 0444 },       { "memory.oom.group", MEMCG_F_GROUP, 0644 },
    };
    if (on == (cg->mem != 0))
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
#else
    (void)cg, (void)on;
#endif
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
    pids_files(cg, 0);
    mem_files(cg, 0);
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
    cg->parent = parent;
    cg->dir = ip;
    cg->refs = 1;
    cg->pids_max = -1;
    if (add_files(cg, 0) < 0 || (parent->pids_on && pids_files(cg, 1) < 0) ||
        (parent->mem_on && mem_files(cg, 1) < 0)) {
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
