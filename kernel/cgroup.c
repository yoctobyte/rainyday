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

   No controllers: cgroup.controllers is empty, so nothing is limited or
   accounted per cgroup (cpu, memory, io, pids are not here); threaded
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
};

static struct cgroup root_cg;

static struct cgroup *cg_of(struct proc *p)
{
    return p->cg ? p->cg : &root_cg;
}

static void put(struct cgroup *cg)
{
    if (--cg->refs == 0 && cg != &root_cg)
        kfree(cg);
}

/* n threads come into (n > 0) or leave (n < 0) cg: the counts up the tree;
   a cgroup whose subtree becomes empty, or no longer empty, says so */
static void count(struct cgroup *cg, int n)
{
    cg->tasks += n;
    for (struct cgroup *c = cg; c; c = c->parent) {
        int was = c->subtree != 0;
        c->subtree += n;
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

void cgroup_exit(struct proc *p)
{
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
    if (cg->children)
        return -EBUSY;                  /* (no processes where child cgroups are, as Linux) */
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

/* /proc/<pid>/cgroup: "0::/path" */
long cgroup_describe(struct proc *p, char *buf, size_t n)
{
    struct cgroup *cg = cg_of(p);
    char path[256];
    if (cg == &root_cg || fs_inner_path(cg->dir, path, sizeof path) < 0)
        memcpy(path, "/", 2);
    return ksnprintf(buf, n, "0::%s\n", path);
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
       F_DESC, F_STAT };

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

static long rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct cgroup *cg = ip->priv;
    if (!cg || cg->dead)
        return -ENODEV;
    char w[64];
    if (write) {
        int r = word(buf, n, w, sizeof w), v;
        if (r < 0)
            return r;
        switch (ip->arg) {
        case F_PROCS:
            if ((r = number(w, &v)) < 0)
                return r;
            if (cg->children && cg != &root_cg)
                return -EBUSY;          /* only leaves hold processes */
            struct proc *p = v ? proc_find_user(v) : current;   /* (as the writer's pid namespace numbers it) */
            if (!p || !live(p))
                return -ESRCH;
            if ((r = may_move(cg_of(p), cg)) < 0)
                return r;
            r = move(p->tgid, cg);
            return r < 0 ? r : (long)n;
        case F_SUBTREE:                 /* "+cpu -io": none of them here */
            return *w ? -ENOENT : (long)n;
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
    case F_CONTROLLERS:
    case F_SUBTREE:     len = ksnprintf(s, sizeof s, "\n"); break;
    case F_EVENTS:      len = ksnprintf(s, sizeof s, "populated %d\nfrozen 0\n", cg->subtree != 0); break;
    case F_TYPE:        len = ksnprintf(s, sizeof s, "domain\n"); break;
    case F_DEPTH:
    case F_DESC:        len = ksnprintf(s, sizeof s, "max\n"); break;
    case F_STAT:        len = ksnprintf(s, sizeof s, "nr_descendants %d\nnr_dying_descendants 0\n",
                                    descendants(cg->dir)); break;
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
    { "cgroup.events", F_EVENTS, 0444, 0 },
    { "cgroup.type", F_TYPE, 0644, 0 },
    { "cgroup.kill", F_KILL, 0200, 0 },
};

static int add_files(struct cgroup *cg, int is_root)
{
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        if (is_root && !files[i].root)
            continue;
        struct inode *ip = fs_kernel_file(cg->dir, files[i].name, S_IFREG | (uint32_t)files[i].mode);
        if (!ip)
            return -ENOMEM;
        ip->uid = cg->dir->uid;
        ip->gid = cg->dir->gid;
        ip->rw = rw;
        ip->arg = files[i].what;
        ip->priv = cg;
        ip->gone = file_gone;
        cg->refs++;
        if (files[i].what == F_EVENTS)
            cg->events = ip;
        if (files[i].what == F_PROCS)
            cg->procs = ip;
    }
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
    if (add_files(cg, 0) < 0) {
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
