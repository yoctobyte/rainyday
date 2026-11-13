/* Namespaces (Linux's kernel/nsproxy.c and fs/nsfs.c). Each process is in
   one namespace of each kind; /proc/<pid>/ns/<kind> is a link to its file
   (an nsfs inode, the namespace's number its inode number), which can be
   opened and given to setns. A namespace lives while a process is in it
   or a descriptor holds its file.

   UTS namespaces (host and domain name), IPC ones (System V IPC and
   POSIX message queues) and mount namespaces (a copy of the mounts, each
   then on its own) are made by clone and unshare with CLONE_NEWUTS,
   CLONE_NEWIPC and CLONE_NEWNS. The other kinds have only their first namespace so
   far: they have files and can be named, and joining that one again does
   nothing; making a new one is refused (EINVAL), as by a kernel built
   without them. */
#include <stdint.h>
#include "ns.h"
#include "proc.h"
#include "cred.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"

#define NSFS_DEV 4                      /* st_dev of every namespace file (0:4) */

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

static void ns_free(struct ns *ns)
{
    if (ns->kind == NS_IPC) {
        if (ns->ipc.space)
            ipc_space_free(ns->ipc.space);
        mqueue_root_free(ns->ipc.mqroot);
    }
    if (ns->kind == NS_MNT)
        mount_ns_free(ns);
    kfree(ns);
}

/* the last descriptor of its file closed */
static void ns_gone(struct inode *ip)
{
    struct ns *ns = ip->priv;
    if (ns->refs == 0 && ns != &first[ns->kind])
        ns_free(ns);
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
    memcpy(first[NS_UTS].uts.host, "gibux", 6);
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
    if (--ns->refs == 0 && ns->inode.opens == 0)
        ns_free(ns);
}

/* p goes into ns (leaving one: from an IPC namespace, its SEM_UNDO
   adjustments are made there first) */
static void enter(struct proc *p, int kind, struct ns *ns)
{
    if (kind == NS_IPC && p == current && p->ns[kind] != ns)
        ipc_exit(p->tgid);
    struct ns *old = p->ns[kind];
    hold(ns);
    p->ns[kind] = ns;
    drop(old);
}

/* a new namespace of this kind, a copy of p's */
static struct ns *copy(struct proc *p, int kind)
{
    struct ns *ns = kzalloc(sizeof *ns);
    if (!ns)
        return 0;
    ns_setup(ns, kind, next_inum++);
    struct ns *from = ns_of(p, kind);
    if (kind == NS_UTS)
        ns->uts = from->uts;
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
    return ns;
}

/* the CLONE_NEW* flags that can be asked for; -EINVAL, -EPERM */
static int check(uint64_t flags)
{
    uint64_t asked = 0, can = kinds[NS_UTS].flag | kinds[NS_IPC].flag | kinds[NS_MNT].flag;
    for (int k = 0; k < NS_KINDS; k++)
        asked |= flags & kinds[k].flag;
    if (!asked)
        return 0;
    if (asked & ~can)
        return -EINVAL;
    return capable(CAP_SYS_ADMIN) ? 1 : -EPERM;
}

#define CLONE_FS 0x200
int ns_clone_check(uint64_t flags)
{
    if ((flags & kinds[NS_MNT].flag) && (flags & CLONE_FS))
        return -EINVAL;                 /* a new mount namespace, a shared root: no */
    int r = check(flags);
    return r < 0 ? r : 0;
}

/* a new process or thread c of p: p's namespaces, or new ones as flags ask */
int ns_fork(struct proc *c, struct proc *p, uint64_t flags)
{
    for (int k = 0; k < NS_KINDS; k++) {
        c->ns[k] = 0;
        if (flags & kinds[k].flag) {
            struct ns *ns = copy(p, k);
            if (!ns) {
                ns_exit(c);
                return -ENOMEM;
            }
            enter(c, k, ns);
        } else if (p->ns[k]) {
            enter(c, k, p->ns[k]);
        }
    }
    return 0;
}

void ns_exit(struct proc *p)
{
    for (int k = 0; k < NS_KINDS; k++) {
        struct ns *ns = p->ns[k];
        p->ns[k] = 0;
        drop(ns);
    }
}

/* unshare's part: 0, -EINVAL, -EPERM, -ENOMEM */
int ns_unshare(uint64_t flags)
{
    int r = check(flags);
    if (r <= 0)
        return r;
    struct proc *p = current;
    struct ns *made[NS_KINDS] = { 0 };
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
        if (made[k])
            enter(p, k, made[k]);
    if (made[NS_MNT]) {                 /* the root and working directory, in the copy */
        mount_ns_translate(&p->cwd);
        mount_ns_translate(&p->root);
    }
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
        for (int k = 0; k < NS_KINDS; k++)
            if ((nstype & kinds[k].flag) && ns_of(t, k) != ns_of(p, k)) {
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
    if (!capable(CAP_SYS_ADMIN) || (ns->kind == NS_MNT && !capable(CAP_SYS_CHROOT)))
        return -EPERM;
    if (ns != ns_of(p, ns->kind)) {
        if (ns->kind == NS_MNT)
            enter_mnt(p, ns);
        else
            enter(p, ns->kind, ns);
    }
    return 0;
}

/* ioctl on a namespace file: NS_GET_NSTYPE, NS_GET_OWNER_UID; -ENOTTY */
#define NS_GET_USERNS    0xb701
#define NS_GET_PARENT    0xb702
#define NS_GET_NSTYPE    0xb703
#define NS_GET_OWNER_UID 0xb704
long ns_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    struct ns *ns = ns_of_inode(f->inode);
    switch (req) {
    case NS_GET_NSTYPE:
        return (long)kinds[ns->kind].flag;
    case NS_GET_OWNER_UID:
        if (ns->kind != NS_USER)
            return -EINVAL;
        if (!uvm_range_ok(current, arg, 4))
            return -EFAULT;
        *(uint32_t *)arg = 0;
        return 0;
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
    case NS_GET_PARENT:                 /* the first pid and user namespaces have none */
        return ns->kind == NS_PID || ns->kind == NS_USER ? -EPERM : -EINVAL;
    }
    return -ENOTTY;
}

/* the text of /proc/<pid>/ns/<kind>: "uts:[4026531838]" */
long ns_link_text(struct ns *ns, char *buf, size_t n)
{
    return ksnprintf(buf, n, "%s:[%lu]", kinds[ns->kind].name, ns->inode.ino);
}
