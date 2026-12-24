/* Namespaces (Linux's kernel/nsproxy.c and fs/nsfs.c). Each process is in
   one namespace of each kind; /proc/<pid>/ns/<kind> is a link to its file
   (an nsfs inode, the namespace's number its inode number), which can be
   opened and given to setns. A namespace lives while a process is in it
   or a descriptor holds its file.

   UTS namespaces (host and domain name), IPC ones (System V IPC and
   POSIX message queues), mount namespaces (a copy of the mounts, each
   then on its own) and pid namespaces (below) are made by clone and
   unshare with CLONE_NEWUTS, CLONE_NEWIPC, CLONE_NEWNS and CLONE_NEWPID.
   User namespaces (CLONE_NEWUSER: systemd's PrivateUsers=) are made by
   the privileged only, as every kind here, and map ids as they are: a
   map may be written once, and only "N N count" lines (the same id
   inside and out); another mapping is refused (EPERM). An id outside the
   map is not yet shown as the overflow id. Capabilities are the
   process's, as they were: none are gained.
   The sandbox-only namespace (0209, CONFIG_SANDBOX_NS): a process without
   CAP_SYS_ADMIN may make a user namespace, with new pid, network and IPC
   ones beside it or later inside it, and nothing else: no mount, UTS,
   cgroup or time namespace, no capabilities, no id translation. Entering
   it sets no_new_privs for good (a set-uid program gains nothing there);
   its creator may write its own uid and gid maps (one line, its own id,
   the gid map after setgroups "deny"), and chroot to any directory
   (fs/mount.c). This is what a browser's sandbox asks of a user namespace:
   only taking away. /proc/sys/user/max_user_namespaces: how many may
   exist (0: none, the opt-out at run time).
   Network namespaces (CLONE_NEWNET) start with a loopback, down, and
   nothing else (net/net.c: a packet's namespace is the work's, net_ctx):
   systemd's PrivateNetwork=; interfaces are moved into one, or made there
   (veth pairs, bridges, TUNs; ticket 0191). The other kinds have only their first
   namespace so far: they have files and can be named, and joining that
   one again does nothing; making a new one is refused (EINVAL), as by a
   kernel built without them. */
#include <stdint.h>
#include "ns.h"
#include "proc.h"
#include "vdso.h"
#include "cgroup.h"
#include "cred.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "uaccess.h"
#include "net/net.h"


static const struct {
    const char *name;
    uint64_t flag;                      /* its CLONE_NEW* */
    uint64_t inum;                      /* the first one's number, as Linux's */
} kinds[NS_KINDS] = {
    [NS_CGROUP] = { "cgroup", 0x02000000, 4026531835u },
    [NS_IPC]    = { "ipc",    0x08000000, 4026531839u },
    [NS_MNT]    = { "mnt",    0x00020000, 4026531841u },
    [NS_NET]    = { "net",    0x40000000, 4026531840u },
    [NS_PID]    = { "pid",    0x20000000, 4026531836u },
    [NS_TIME]   = { "time",   0x00000080, 4026531834u },
    [NS_USER]   = { "user",   0x10000000, 4026531837u },
    [NS_UTS]    = { "uts",    0x04000000, 4026531838u },
};

static struct ns first[NS_KINDS];
static uint64_t next_inum = 4026532000u;

/* the namespace file can be opened, not read or written */
static long ns_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip, (void)off, (void)buf, (void)n, (void)write;
    return -EINVAL;
}

static void drop_parent(struct ns *ns);

int max_user_namespaces = 1024;            /* (0209) */
static int sandbox_userns;              /* sandbox user namespaces alive */

static void ns_free(struct ns *ns)
{
    if (ns->kind == NS_USER && ns->user.sandbox)
        sandbox_userns--;
    if (ns->kind == NS_IPC) {
        if (ns->ipc.space)
            ipc_space_free(ns->ipc.space);
        mqueue_count_gone(&ns->ipc.mqueues);
        mqueue_root_free(ns->ipc.mqroot);
    }
    if (ns->kind == NS_MNT)
        mount_ns_free(ns);
    if (ns->kind == NS_PID)
        drop_parent(ns);
    if (ns->kind == NS_CGROUP && ns->cgroup.root)
        cgroup_ns_drop(ns->cgroup.root);
    if (ns->kind == NS_NET && ns->net.nif) {
        net_ns_dying(ns);               /* (its interfaces first; then it is freed there) */
        return;
    }
    kfree(ns);
}

/* the last descriptor of its file closed */
static void ns_gone(struct inode *ip)
{
    struct ns *ns = ip->priv;
    if (ns->refs == 0 && ns != &first[ns->kind] && !(ns->kind == NS_NET && ns->net.holds))
        ns_free(ns);
}

/* a namespace's file (statfs: NSFS_MAGIC) */
int ns_file(const struct inode *ip)
{
    return ip && ip->gone == ns_gone;
}

static void ns_setup(struct ns *ns, int kind, uint64_t inum)
{
    ns->kind = kind;
    ns->inode.ino = inum;
    ns->inode.mode = S_IFREG | 0444;
    ns->inode.nlink = 0;                /* in no directory: goes with its last open (ns_gone) */
    ns->inode.dev = NSFS_DEV;
    ns->inode.rw = ns_rw;
    ns->inode.gone = ns_gone;
    ns->inode.priv = ns;
}

static void first_setup(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    for (int k = 0; k < NS_KINDS; k++)
        ns_setup(&first[k], k, kinds[k].inum);
    first[NS_TIME].time.entered = 1;    /* (the first's offsets: zero, for good) */
    memcpy(first[NS_UTS].uts.host, "rainyday", 9);
    memcpy(first[NS_UTS].uts.domain, "(none)", 7);
}

struct ns *ns_of(struct proc *p, int kind)
{
    first_setup();
    return p && p->ns[kind] ? p->ns[kind] : &first[kind];
}

const char *ns_kind_name(int kind)
{
    return kinds[kind].name;
}

uint64_t ns_flag(int kind)
{
    return kinds[kind].flag;
}

/* the namespace a namespace file is, or 0 */
struct ns *ns_of_inode(struct inode *ip)
{
    return ip && ip->rw == ns_rw ? ip->priv : 0;
}

static void hold(struct ns *ns)
{
    ns->refs++;
}

static void drop(struct ns *ns)
{
    if (!ns || ns == &first[ns->kind])
        return;
    if (--ns->refs == 0 && ns->inode.opens == 0 && !(ns->kind == NS_NET && ns->net.holds))
        ns_free(ns);
}

/* /proc/<pid>/uid_map, gid_map (which 0, 1) and setgroups (2) */
long userns_map_rw(struct proc *p, int which, uint64_t off, void *buf, uint64_t n, int write)
{
    struct ns *ns = ns_of(p, NS_USER);
    int first_ns = ns == &first[NS_USER];
    char t[100];
    if (!write) {
        long len;
        if (which == 2)
            len = ksnprintf(t, sizeof t, "%s\n", ns->user.deny_groups ? "deny" : "allow");
        else if (first_ns)
            len = ksnprintf(t, sizeof t, "%10u %10u %10u\n", 0, 0, 0xFFFFFFFFu);
        else
            len = ksnprintf(t, sizeof t, "%s", ns->user.map[which]);
        if (off >= (uint64_t)len)
            return 0;
        if (n > (uint64_t)len - off)
            n = (uint64_t)len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    if (off != 0 || first_ns)
        return -EPERM;                  /* (the first namespace's are fixed) */
    /* a sandbox's creator writes its own maps without the capabilities (0209) */
    int sb = ns->user.sandbox && !(capable(CAP_SETUID) && capable(CAP_SETGID));
    if (sb && current->euid != ns->owner)
        return -EPERM;
    if (!sb && (!capable(CAP_SETUID) || !capable(CAP_SETGID)))
        return -EPERM;
    if (sb && which == 1 && !ns->user.deny_groups)
        return -EPERM;                  /* (setgroups "deny" first, as Linux) */
    if (which == 2) {
        if (n >= 4 && memcmp(buf, "deny", 4) == 0)
            ns->user.deny_groups = 1;
        else if (n >= 5 && memcmp(buf, "allow", 5) == 0) {
            if (ns->user.deny_groups)
                return -EPERM;          /* (no way back, as Linux) */
        } else
            return -EINVAL;
        return (long)n;
    }
    if (ns->user.map[which][0])
        return -EPERM;                  /* written once */
    if (n == 0 || n >= sizeof ns->user.map[which])
        return -EINVAL;
    /* lines "inside outside count": only inside == outside */
    char out[sizeof ns->user.map[0]];  /* (each line made 33 bytes: room for the 5) */
    size_t o = 0;
    const char *s = buf;
    uint64_t i = 0;
    int lines = 0;
    while (i < n) {
        uint32_t v[3];
        for (int k = 0; k < 3; k++) {
            while (i < n && (s[i] == ' ' || s[i] == '\t'))
                i++;
            if (i >= n || s[i] < '0' || s[i] > '9')
                return -EINVAL;
            uint64_t x = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9' && x <= 0xFFFFFFFFu)
                x = x * 10 + (uint64_t)(s[i++] - '0');
            if (x > 0xFFFFFFFFu)
                return -EINVAL;
            v[k] = (uint32_t)x;
        }
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i < n && s[i] != '\n')
            return -EINVAL;
        i++;
        if (!v[2] || ++lines > 5)
            return -EINVAL;
        if (v[0] != v[1])
            return -EPERM;              /* (ids are not translated: the same only) */
        if (sb && (lines > 1 || v[2] != 1 || v[1] != (which ? ns->user.owner_gid : ns->owner)))
            return -EPERM;              /* (a sandbox: its creator's own id, once) */
        int w = ksnprintf(out + o, sizeof out - o, "%10u %10u %10u\n", v[0], v[1], v[2]);
        if (w < 0 || (size_t)w >= sizeof out - o)
            return -EINVAL;
        o += (size_t)w;
    }
    memcpy(ns->user.map[which], out, o + 1);
    return (long)n;
}

/* does p's user namespace map uid (gid: 1) id? The first maps all; one
   whose map is not written yet, none (Linux's make_kuid: setuid there is
   EINVAL, so a process cannot keep acting as its outside self unmapped) */
int userns_id_mapped(struct proc *p, int gid, uint32_t id)
{
    struct ns *ns = ns_of(p, NS_USER);
    if (ns == &first[NS_USER])
        return 1;
    const char *m = ns->user.map[gid ? 1 : 0];
    while (*m) {                        /* (lines "%10u %10u %10u\n": inside, outside, count) */
        uint64_t v[3];
        for (int k = 0; k < 3; k++) {
            while (*m == ' ')
                m++;
            uint64_t x = 0;
            while (*m >= '0' && *m <= '9')
                x = x * 10 + (uint64_t)(*m++ - '0');
            v[k] = x;
        }
        while (*m && *m != '\n')
            m++;
        if (*m)
            m++;
        if (id >= v[0] && (uint64_t)id < v[0] + v[2])
            return 1;
    }
    return 0;
}

/* may setgroups(2) run in p's user namespace? Not once "deny" is written
   to its setgroups, nor before its gid_map is (Linux's
   userns_may_setgroups: else a process dropping a group it is denied by
   could get past the denial) */
int userns_may_setgroups(struct proc *p)
{
    struct ns *ns = ns_of(p, NS_USER);
    if (ns == &first[NS_USER])
        return 1;
    return !ns->user.deny_groups && ns->user.map[1][0];
}

uint32_t userns_show(int which, uint32_t id)
{
    if (!current)
        return id;
    struct ns *ns = ns_of(current, NS_USER);
    if (ns == &first[NS_USER])
        return id;
    const char *m = ns->user.map[which];
    while (*m) {                        /* lines "inside outside count" (inside == outside) */
        uint64_t v[3];
        for (int k = 0; k < 3; k++) {
            while (*m == ' ')
                m++;
            v[k] = 0;
            while (*m >= '0' && *m <= '9')
                v[k] = v[k] * 10 + (uint64_t)(*m++ - '0');
        }
        if (*m == '\n')
            m++;
        if (id >= v[0] && id - v[0] < v[2])
            return id;
    }
    return 65534;                       /* (the overflow ids: not in the map, or none yet) */
}

struct ns *net_first(void)
{
    first_setup();
    return &first[NS_NET];
}

/* a network namespace lives while a socket of it or a packet in it does */
void net_hold(struct ns *net)
{
    if (net && net != &first[NS_NET])
        net->net.holds++;
}

void net_put(struct ns *net)
{
    if (!net || net == &first[NS_NET])
        return;
    if (--net->net.holds == 0 && net->refs == 0 && net->inode.opens == 0)
        ns_free(net);
}

/* p goes into ns (leaving one: from an IPC namespace, its SEM_UNDO
   adjustments are made there first) */
/* p made or joined a sandbox user namespace (not one inherited): the full
   sets there, as Linux's set_cred_user_ns. They count for nothing (cred.c's
   has_cap); Firefox and Chromium raise and drop them (0209) */
static void sandbox_caps(struct proc *p, struct ns *ns)
{
    if (!ns->user.sandbox)
        return;
    p->cap_perm = p->cap_eff = p->cap_bset = CAP_FULL;
    p->cap_inh = p->cap_amb = 0;
}

static void enter(struct proc *p, int kind, struct ns *ns)
{
    if (kind == NS_IPC && p == current && p->ns[kind] != ns)
        ipc_exit(p->tgid);
    struct ns *old = p->ns[kind];
    hold(ns);
    p->ns[kind] = ns;
    if (kind == NS_USER && ns->user.sandbox)
        p->no_new_privs = 1;            /* (for good: a sandbox takes away only, 0209) */
    if (kind == NS_TIME)
        ns->time.entered = 1;           /* (its offsets fixed from now on) */
    drop(old);
}

/* a new namespace of this kind, a copy of p's */
static struct ns *copy(struct proc *p, int kind)
{
    struct ns *ns = kzalloc(sizeof *ns);
    if (!ns)
        return 0;
    ns_setup(ns, kind, next_inum++);
    ns->owner = current ? current->euid : 0;
    struct ns *from = ns_of(p, kind);
    if (kind == NS_USER && (from->user.sandbox || !capable(CAP_SYS_ADMIN))) {
        ns->user.sandbox = 1;           /* (0209: made without the privilege, or inside such a one) */
        ns->user.owner_gid = current ? current->egid : 0;
        sandbox_userns++;
    }
    if (kind == NS_UTS)
        ns->uts = from->uts;
    if (kind == NS_TIME)                /* (the offsets of the one p's children go in: Linux's copy_time_ns) */
        memcpy(ns->time.off, timens_children(p)->time.off, sizeof ns->time.off);
    if (kind == NS_CGROUP)              /* its root: where p is now (Linux's copy_cgroup_ns) */
        ns->cgroup.root = cgroup_ns_take(p);
    if (kind == NS_IPC) {               /* empty */
        ns->ipc.space = ipc_space_new();
        ns->ipc.mqroot = mqueue_new_root();
        if (!ns->ipc.space || !ns->ipc.mqroot) {
            ns_free(ns);
            return 0;
        }
    }
    if (kind == NS_MNT && !(ns->mnt.root = mount_ns_copy(from, ns))) {
        ns_free(ns);
        return 0;
    }
    if (kind == NS_NET && net_ns_new(ns) < 0) {
        kfree(ns);
        return 0;
    }
    if (kind == NS_PID) {               /* below the one p's children go in, empty */
        struct ns *up = pidns_children(p);
        if (up->pid.level + 1 >= PIDNS_LEVELS) {
            kfree(ns);
            return 0;
        }
        ns->pid.level = up->pid.level + 1;
        ns->pid.parent = up;
        ns->pid.next = 1;
        hold(up);
    }
    return ns;
}

int userns_sandboxed(struct proc *p)
{
    return p && ns_of(p, NS_USER)->user.sandbox;
}

/* the CLONE_NEW* flags that can be asked for; -EINVAL, -EPERM */
static int check(uint64_t flags)
{
    uint64_t asked = 0, can = kinds[NS_UTS].flag | kinds[NS_IPC].flag | kinds[NS_MNT].flag |
                              kinds[NS_PID].flag | kinds[NS_NET].flag | kinds[NS_USER].flag |
                              kinds[NS_CGROUP].flag | kinds[NS_TIME].flag;
    for (int k = 0; k < NS_KINDS; k++)
        asked |= flags & kinds[k].flag;
    if (!asked)
        return 0;
    if (asked & ~can)
        return -EINVAL;
    if (capable(CAP_SYS_ADMIN))
        return 1;
    /* without it: the sandbox-only kinds, a user namespace among them or
       one entered already (0209) */
    uint64_t sb = kinds[NS_USER].flag | kinds[NS_PID].flag | kinds[NS_NET].flag | kinds[NS_IPC].flag;
    if (!SANDBOX_NS || (asked & ~sb) || !((asked & kinds[NS_USER].flag) || userns_sandboxed(current)))
        return -EPERM;
    if ((asked & kinds[NS_USER].flag) && sandbox_userns >= max_user_namespaces)
        return -ENOSPC;                 /* (as Linux past max_user_namespaces) */
    return 1;
}

#define CLONE_FS     0x200
#define CLONE_PARENT 0x8000
#define CLONE_THREAD 0x10000
int ns_clone_check(uint64_t flags)
{
    if ((flags & kinds[NS_MNT].flag) && (flags & CLONE_FS))
        return -EINVAL;                 /* a new mount namespace, a shared root: no */
    if ((flags & kinds[NS_PID].flag) && (flags & (CLONE_THREAD | CLONE_PARENT)))
        return -EINVAL;
    /* a thread is in its process's pid namespace: not one it set for children */
    if ((flags & CLONE_THREAD) && current && pidns_children(current) != pidns_active(current))
        return -EINVAL;
    int r = check(flags);
    return r < 0 ? r : 0;
}

/* a new process or thread c of p: p's namespaces, or new ones as flags ask */
int ns_fork(struct proc *c, struct proc *p, uint64_t flags)
{
    c->pidns_child = 0;
    c->timens_child = 0;
    for (int k = 0; k < NS_KINDS; k++) {
        c->ns[k] = 0;
        if (k == NS_TIME) {
            /* a thread: its process's; a process: the one p's children go in, or a new one */
            struct ns *ns = (flags & CLONE_THREAD) ? ns_of(p, k) : timens_children(p);
            if ((flags & kinds[k].flag) && !(ns = copy(p, k))) {
                ns_exit(c);
                return -ENOMEM;
            }
            if (ns != &first[NS_TIME])
                enter(c, k, ns);
            if (!(flags & CLONE_THREAD))
                vdso_timens(c);         /* (its memory: a copy of p's, or p's own) */
            continue;
        }
        if (k == NS_PID) {
            /* the namespace p's children go in, or a new one below it */
            struct ns *ns = pidns_children(p);
            if ((flags & kinds[k].flag) && !(ns = copy(p, k))) {
                ns_exit(c);
                return -ENOMEM;
            }
            if (ns != &first[NS_PID])
                enter(c, k, ns);
            continue;
        }
        if (flags & kinds[k].flag) {
            struct ns *ns = copy(p, k);
            if (!ns) {
                ns_exit(c);
                return -ENOMEM;
            }
            enter(c, k, ns);            /* (a new user namespace's sets: ns_fork_caps, after cred_fork) */
        } else if (p->ns[k]) {
            enter(c, k, p->ns[k]);
        }
    }
    return 0;
}

/* after fork copied p's sets and no_new_privs to c: in a sandbox user
   namespace c has no_new_privs (enter() set it before the copy undid it),
   and a child made in a new one gets the full sets there (0209) */
void ns_fork_caps(struct proc *c, uint64_t flags)
{
    if (!userns_sandboxed(c))
        return;
    c->no_new_privs = 1;
    if (flags & kinds[NS_USER].flag)
        sandbox_caps(c, ns_of(c, NS_USER));
}

void ns_exit(struct proc *p)
{
    for (int k = 0; k < NS_KINDS; k++) {
        struct ns *ns = p->ns[k];
        p->ns[k] = 0;
        drop(ns);
    }
    struct ns *ch = p->pidns_child;
    p->pidns_child = 0;
    drop(ch);
    ch = p->timens_child;
    p->timens_child = 0;
    drop(ch);
}

static void set_children(struct proc *p, struct ns *ns);
static void set_time_children(struct proc *p, struct ns *ns);

/* unshare's part: 0, -EINVAL, -EPERM, -ENOMEM */
int ns_unshare(uint64_t flags)
{
    int r = check(flags);
    if (r <= 0)
        return r;
    struct proc *p = current;
    struct ns *made[NS_KINDS] = { 0 };
    if ((flags & kinds[NS_PID].flag) && pidns_children(p) != pidns_active(p))
        return -EINVAL;                 /* (one already set for the children) */
    for (int k = 0; k < NS_KINDS; k++)
        if (flags & kinds[k].flag) {
            if (!(made[k] = copy(p, k))) {
                for (int j = 0; j < k; j++)
                    if (made[j])
                        ns_free(made[j]);
                return -ENOMEM;
            }
        }
    for (int k = 0; k < NS_KINDS; k++)
        if (made[k] && k == NS_PID)
            set_children(p, made[k]);   /* for its children; it stays where it is */
        else if (made[k] && k == NS_TIME)
            set_time_children(p, made[k]);      /* (the same) */
        else if (made[k]) {
            enter(p, k, made[k]);
            if (k == NS_USER)
                sandbox_caps(p, made[k]);
        }
    if (made[NS_MNT]) {                 /* the root and working directory, in the copy */
        mount_ns_translate(&p->cwd);
        mount_ns_translate(&p->root);
    }
    return 0;
}

/* the pid namespace p's children go in */
static void set_children(struct proc *p, struct ns *ns)
{
    struct ns *old = p->pidns_child;
    if (ns == pidns_active(p)) {
        p->pidns_child = 0;
    } else {
        hold(ns);
        p->pidns_child = ns;
    }
    drop(old);
}

/* the time namespace p's children go in */
static void set_time_children(struct proc *p, struct ns *ns)
{
    struct ns *old = p->timens_child;
    if (ns == ns_of(p, NS_TIME)) {
        p->timens_child = 0;
    } else {
        hold(ns);
        p->timens_child = ns;
    }
    drop(old);
}

/* p in the first time namespace: its clocks as the host's (the vDSO's fast vvar page) */
int timens_initial(struct proc *p)
{
    return ns_of(p, NS_TIME) == &first[NS_TIME];
}

struct ns *timens_children(struct proc *p)
{
    return p && p->timens_child ? p->timens_child : ns_of(p, NS_TIME);
}

/* into a time namespace (setns): p and its children (Linux's timens_install) */
static void enter_time(struct proc *p, struct ns *ns)
{
    enter(p, NS_TIME, ns);
    set_time_children(p, ns);
    vdso_timens(p);
}

/* into a pid namespace (setns): for the children, and only one at or
   below the caller's own */
static int enter_pid(struct proc *p, struct ns *ns)
{
    if (!pidns_contains(pidns_active(p), ns))
        return -EINVAL;
    set_children(p, ns);
    return 0;
}

/* into another mount namespace: at its root (as Linux's mntns_install) */
static void enter_mnt(struct proc *p, struct ns *ns)
{
    enter(p, NS_MNT, ns);
    p->root.mnt = 0;
    p->root.ip = 0;
    p->cwd = mount_ns_root();
}

/* setns(fd, nstype): into the namespace of a namespace file, or into the
   namespaces (nstype's kinds) of the process a pidfd names */
long sys_setns(long fd, uint64_t nstype)
{
    struct file *f = fd_get_raw(fd);
    if (!f)
        return -EBADF;
    struct proc *p = current;
    if (f->kind == FILE_PIDFD) {
        uint64_t all = 0;
        for (int k = 0; k < NS_KINDS; k++)
            all |= kinds[k].flag;
        if (!nstype || (nstype & ~all))
            return -EINVAL;
        long err = 0;
        struct proc *t = pidfd_proc((int)fd, 0, &err);
        if (!t)
            return err ? err : -ESRCH;
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        if ((nstype & kinds[NS_MNT].flag) && !capable(CAP_SYS_CHROOT))
            return -EPERM;
        if ((nstype & kinds[NS_MNT].flag) && fs_is_shared(p))
            return -EINVAL;             /* (its root would change for a thread not in the namespace: Linux's rule) */
        if ((nstype & kinds[NS_PID].flag) && !pidns_contains(pidns_active(p), ns_of(t, NS_PID)))
            return -EINVAL;
        for (int k = 0; k < NS_KINDS; k++)
            if ((nstype & kinds[k].flag) && k == NS_PID)
                enter_pid(p, ns_of(t, k));
            else if ((nstype & kinds[k].flag) && k == NS_TIME)
                enter_time(p, ns_of(t, k));
            else if ((nstype & kinds[k].flag) && ns_of(t, k) != ns_of(p, k)) {
                if (k == NS_MNT)
                    enter_mnt(p, ns_of(t, k));
                else
                    enter(p, k, ns_of(t, k));
            }
        return 0;
    }
    struct ns *ns = f->kind == FILE_INODE ? ns_of_inode(f->inode) : 0;
    if (!ns || (nstype && nstype != kinds[ns->kind].flag))
        return -EINVAL;
    /* a user namespace its owner may join without CAP_SYS_ADMIN, as Linux
       (its owner holds every capability in it there); here joining one
       gains nothing (ids as they are, capabilities kept), it only maps */
    int owner_joins = ns->kind == NS_USER && ns != &first[NS_USER] && ns->owner == current->euid &&
                      ns_of(p, NS_USER) == &first[NS_USER];
    if ((!owner_joins && !capable(CAP_SYS_ADMIN)) || (ns->kind == NS_MNT && !capable(CAP_SYS_CHROOT)))
        return -EPERM;
    if (ns->kind == NS_MNT && fs_is_shared(p))
        return -EINVAL;
    if (ns->kind == NS_PID)
        return enter_pid(p, ns);
    if (ns->kind == NS_TIME) {
        enter_time(p, ns);
        return 0;
    }
    if (ns != ns_of(p, ns->kind)) {
        if (ns->kind == NS_MNT)
            enter_mnt(p, ns);
        else
            enter(p, ns->kind, ns);
        if (ns->kind == NS_USER)
            sandbox_caps(p, ns);
    }
    return 0;
}

/* ioctl on a namespace file: NS_GET_NSTYPE, NS_GET_OWNER_UID; -ENOTTY */
#define NS_GET_USERNS    0xb701
#define NS_GET_PARENT    0xb702
#define NS_GET_NSTYPE    0xb703
#define NS_GET_OWNER_UID 0xb704
long ns_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct ns *ns = ns_of_inode(f->inode);
    switch (req) {
    case NS_GET_NSTYPE:
        return (long)kinds[ns->kind].flag;
    case NS_GET_OWNER_UID:
        if (ns->kind != NS_USER)
            return -EINVAL;
    {
        uint32_t uid = ns->owner;
        return put_user(uid, arg);
    }
    case NS_GET_USERNS: {               /* its owner: the first user namespace */
        if (ns->kind == NS_USER)
            return -EPERM;              /* (the first one has none) */
        struct file *u = file_open_inode(&first[NS_USER].inode, 0);     /* (read-only) */
        if (!u)
            return -ENOMEM;
        int fd = fd_install(u, 0, 1);
        if (fd < 0)
            file_close(u);
        return fd;
    }
    case NS_GET_PARENT: {               /* the first pid and user namespaces have none */
        if (ns->kind != NS_PID)
            return ns->kind == NS_USER ? -EPERM : -EINVAL;
        struct ns *up = ns->pid.parent;
        if (!up || !pidns_contains(pidns_active(current), up))
            return -EPERM;              /* (none, or above the caller's) */
        struct file *u = file_open_inode(&up->inode, 0);
        if (!u)
            return -ENOMEM;
        int fd = fd_install(u, 0, 1);
        if (fd < 0)
            file_close(u);
        return fd;
    }
    }
    return -ENOTTY;
}

/* the text of /proc/<pid>/ns/<kind>: "uts:[4026531838]" */
long ns_link_text(struct ns *ns, char *buf, size_t n)
{
    return ksnprintf(buf, n, "%s:[%llu]", kinds[ns->kind].name, ns->inode.ino);
}

/* ---- pid namespaces ----

   A process has a pid in its own namespace and in each one above it, up
   to the first, where it is the global pid the kernel uses inside. The
   first process in a namespace is its 1, its init: orphans in it go to
   it, it gets only the signals it has handlers for from inside, and when
   it exits everything else in the namespace is killed and nothing new
   may join. A process in the first namespace needs no record; one below
   it has a record of its numbers, kept while any process still uses the
   number (as a pid, a process, a group or a session id). */

struct pidrec {
    int gpid;                           /* 0: a free record */
    struct ns *ns;                      /* the deepest namespace it is in */
    int nr[PIDNS_LEVELS];               /* its number at each level; nr[0] = gpid */
};

static struct pidrec recs[4 * NPROC];
#define NRECS (int)(sizeof recs / sizeof recs[0])
static int recs_hi;                     /* records 0..recs_hi-1 have been used (scans stop there) */

static void drop_parent(struct ns *ns)
{
    drop(ns->pid.parent);
    ns->pid.parent = 0;
}

struct ns *pidns_active(struct proc *p)
{
    return ns_of(p, NS_PID);
}

struct ns *pidns_children(struct proc *p)
{
    return p && p->pidns_child ? p->pidns_child : pidns_active(p);
}

int pidns_contains(struct ns *outer, struct ns *inner)
{
    for (struct ns *n = inner; n; n = n->pid.parent)
        if (n == outer)
            return 1;
    return outer == &first[NS_PID];
}

static struct pidrec *rec_of(int gpid)
{
    for (int i = 0; i < recs_hi; i++)
        if (recs[i].gpid == gpid)
            return &recs[i];
    if (!gpid && recs_hi < NRECS)
        return &recs[recs_hi++];        /* (a free one: the next never used) */
    return 0;
}

/* a number some process still has as its pid, process, group or session */
static int in_use(int gpid, struct proc *except)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q != except && q->state != P_UNUSED &&
            (q->pid == gpid || q->tgid == gpid || q->pgid == gpid || q->sid == gpid))
            return 1;
    }
    return 0;
}

/* a namespace's next number: as pid_next, within it */
static int ns_next_nr(struct ns *n)
{
    for (int tries = 0; tries <= pid_max; tries++) {
        if (n->pid.next >= pid_max) {
            n->pid.next = pid_max > 300 ? 300 : 2;
            n->pid.wrapped = 1;
        }
        int v = n->pid.next++;
        if (!n->pid.wrapped)
            return v;
        int taken = 0;
        for (int i = 0; i < recs_hi && !taken; i++)
            taken = recs[i].gpid && in_use(recs[i].gpid, 0) && pid_nr_ns(recs[i].gpid, n) == v;
        if (!taken)
            return v;
    }
    return n->pid.next++;
}

int pidns_assign(struct proc *c)
{
    struct ns *ns = pidns_active(c);
    if (ns->pid.level == 0)
        return 0;
    for (struct ns *n = ns; n && n->pid.level > 0; n = n->pid.parent)
        if (n->pid.dead)
            return -ENOMEM;             /* its init is gone (as Linux) */
    struct pidrec *r = rec_of(0);
    if (!r) {                           /* full: let go of what nobody uses any more */
        for (int i = 0; i < recs_hi; i++)
            if (recs[i].gpid && !in_use(recs[i].gpid, 0)) {
                drop(recs[i].ns);
                recs[i].gpid = 0;
            }
        if (!(r = rec_of(0)))
            return -EAGAIN;
    }
    memset(r, 0, sizeof *r);
    r->gpid = c->pid;
    r->ns = ns;
    hold(ns);
    r->nr[0] = c->pid;
    for (struct ns *n = ns; n->pid.level > 0; n = n->pid.parent)
        r->nr[n->pid.level] = ns_next_nr(n);
    if (r->nr[ns->pid.level] == 1)
        ns->pid.init = c->pid;
    return 0;
}

void pidns_release(struct proc *p)
{
    int ids[4] = { p->pid, p->tgid, p->pgid, p->sid };
    for (int i = 0; i < 4; i++) {
        struct pidrec *r = ids[i] > 0 ? rec_of(ids[i]) : 0;
        if (r && !in_use(ids[i], p)) {
            drop(r->ns);
            r->gpid = 0;
        }
    }
}

int pid_nr_ns(int gpid, struct ns *ns)
{
    if (gpid <= 0)
        return 0;
    int level = ns->pid.level;
    if (level == 0)
        return gpid;                    /* the first namespace sees everyone */
    struct pidrec *r = rec_of(gpid);
    if (!r || r->ns->pid.level < level)
        return 0;
    struct ns *n = r->ns;
    while (n->pid.level > level)
        n = n->pid.parent;
    return n == ns ? r->nr[level] : 0;
}

int pid_vnr(int gpid)
{
    return pid_nr_ns(gpid, pidns_active(current));
}

int pid_global(int vpid)
{
    struct ns *ns = pidns_active(current);
    if (vpid <= 0)
        return 0;
    if (ns->pid.level == 0)
        return vpid;
    for (int i = 0; i < recs_hi; i++)
        if (recs[i].gpid && pid_nr_ns(recs[i].gpid, ns) == vpid)
            return recs[i].gpid;
    return 0;
}

int pidns_is_init(struct proc *p)
{
    struct ns *ns = pidns_active(p);
    return ns->pid.level > 0 && ns->pid.init == p->tgid;
}

/* NSpid and the like: the pid in from and in each namespace below it that
   it is in, down to its own; how many */
int pidns_levels(int gpid, struct ns *from, int *nrs, int max)
{
    int top = from->pid.level, n = 0;
    struct pidrec *r = rec_of(gpid);
    int deepest = r ? r->ns->pid.level : 0;
    if (!pid_nr_ns(gpid, from))
        return 0;
    for (int l = top; l <= deepest && n < max; l++)
        nrs[n++] = l == 0 ? gpid : r->nr[l];
    return n;
}

/* ---- time namespaces (ticket 0095): offsets to CLOCK_MONOTONIC and CLOCK_BOOTTIME, as Linux's.
   Rainyday has no vDSO: every clock read is a system call, which adds them (syscall.c's now()); a
   time given in a namespace (an absolute timer, deadline) is taken back to the host's here ---- */

static int timens_which(int clock)
{
    if (clock == 1 || clock == 4 || clock == 6)     /* MONOTONIC, MONOTONIC_RAW, MONOTONIC_COARSE */
        return 0;
    if (clock == 7 || clock == 9)                   /* BOOTTIME, BOOTTIME_ALARM */
        return 1;
    return -1;
}

void timens_apply(int clock, int64_t *sec, int64_t *nsec, int dir)
{
    int w = timens_which(clock);
    struct ns *ns = current ? ns_of(current, NS_TIME) : &first[NS_TIME];
    if (w < 0 || ns == &first[NS_TIME])
        return;
    int64_t s = *sec + dir * ns->time.off[w][0], n = *nsec + dir * ns->time.off[w][1];
    while (n < 0)
        n += 1000000000, s--;
    while (n >= 1000000000)
        n -= 1000000000, s++;
    if (s < 0)                          /* (before the host's clock began: its start) */
        s = n = 0;
    *sec = s, *nsec = n;
}

/* /proc/<pid>/timens_offsets: the namespace its children go in; "monotonic SEC NSEC", "boottime ...".
   Written (lines "CLOCK SEC NSEC", CLOCK 1 or 7 or the name) before a process is in it, with CAP_SYS_TIME */
long timens_offsets_rw(struct proc *p, uint64_t off, void *buf, uint64_t n, int write)
{
    struct ns *ns = timens_children(p);
    if (!write) {
        char t[96];
        long len = ksnprintf(t, sizeof t, "monotonic %lld %lld\nboottime %lld %lld\n",
                             (long long)ns->time.off[0][0], (long long)ns->time.off[0][1],
                             (long long)ns->time.off[1][0], (long long)ns->time.off[1][1]);
        if (off >= (uint64_t)len)
            return 0;
        if (n > (uint64_t)len - off)
            n = (uint64_t)len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    if (!capable(CAP_SYS_TIME))
        return -EPERM;
    if (ns->time.entered)
        return -EACCES;                 /* (fixed once a process is in it; the first's always) */
    if (off != 0 || n == 0 || n > 256)
        return -EINVAL;
    char t[257];
    memcpy(t, buf, n);
    t[n] = 0;
    int64_t want[2][2];
    memcpy(want, ns->time.off, sizeof want);
    for (char *l = t; *l;) {
        while (*l == ' ' || *l == '\n')
            l++;
        if (!*l)
            break;
        int w = -1;
        if (!strncmp(l, "monotonic", 9))
            w = 0, l += 9;
        else if (!strncmp(l, "boottime", 8))
            w = 1, l += 8;
        else {
            long c = 0;
            while (*l >= '0' && *l <= '9')
                c = c * 10 + (*l++ - '0');
            w = c == 1 ? 0 : c == 7 ? 1 : -1;
        }
        int64_t v[2];
        for (int i = 0; i < 2; i++) {
            while (*l == ' ' || *l == '\t')
                l++;
            int neg = *l == '-';
            if (neg)
                l++;
            if (*l < '0' || *l > '9')
                return -EINVAL;
            int64_t x = 0;
            while (*l >= '0' && *l <= '9') {
                if (x > 1000000000000LL)
                    return -ERANGE;
                x = x * 10 + (*l++ - '0');
            }
            v[i] = neg ? -x : x;
        }
        while (*l == ' ' || *l == '\t')
            l++;
        if (w < 0 || (*l && *l != '\n') || v[1] < 0 || v[1] >= 1000000000)
            return -EINVAL;
        /* (the clock it gives must not go below 0 now: Linux's ERANGE) */
        int64_t s, ns_;
        if (clock_read_host(w ? 7 : 1, &s, &ns_) < 0)
            return -EINVAL;
        if (s + v[0] + (ns_ + v[1] >= 1000000000 ? 1 : 0) < 0)
            return -ERANGE;
        want[w][0] = v[0], want[w][1] = v[1];
    }
    memcpy(ns->time.off, want, sizeof want);
    return (long)n;
}
