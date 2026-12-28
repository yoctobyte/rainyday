/* Rainyday: Landlock (ticket 0069), Linux's unprivileged sandbox, ABI 6.
   A process makes a ruleset (landlock_create_ruleset: the rights it will
   handle), adds rules to it (add_rule: a directory or file and the rights
   allowed beneath it; a TCP port and bind or connect), and restricts itself
   with it (restrict_self, with no_new_privs or CAP_SYS_ADMIN). From then
   on it and everything it starts carry the ruleset as a layer of their
   domain (a copy: later rules change nothing); a domain has at most 16
   layers, and each only takes away: an access a layer handles must be
   allowed by one of that layer's rules on the way from the file up to the
   root (across mount points, as Linux walks: the real root, not a chroot's).

   Rights (ABI 1-4): execute, write file, read file, read dir, remove dir,
   remove file, make char/dir/reg/sock/fifo/block/sym; refer (ABI 2:
   rename or link into another directory, allowed only where both sides
   grant it and the file gains no right by moving); truncate (ABI 3:
   truncate, O_TRUNC, ftruncate of a file opened where it was allowed);
   TCP bind and connect by port (ABI 4). A layer that handles some file
   right but not refer denies every move between directories (EXDEV), as
   Linux's. Also as Linux's: a sandboxed process may trace (ptrace,
   process_vm_*, /proc/PID/mem) only processes in its domain or below it.
   Not yet: IOCTL_DEV (ABI 5), the scopes (ABI 6: abstract unix sockets,
   signals). */
#include <stdint.h>
#include "landlock.h"
#include "proc.h"
#include "fs.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "lib/string.h"

#define ABI_VERSION 6
#define CREATE_RULESET_VERSION 1u
#define RULE_PATH_BENEATH 1
#define RULE_NET_PORT 2
#define MAX_LAYERS 16

#define FS_ALL ((1ull << 16) - 1)       /* execute .. ioctl_dev */
#define NET_ALL 3ull                    /* bind, connect */
#define SCOPE_ALL 3ull                  /* abstract unix sockets, signals (ABI 6) */
/* the rights a rule on a file (not a directory) may give */
#define FS_FILE (LL_EXECUTE | LL_WRITE_FILE | LL_READ_FILE | LL_TRUNCATE | LL_IOCTL_DEV)

struct rule {
    struct inode *ip;           /* (held) */
    uint64_t allowed;
    struct rule *next;
};

struct port_rule {
    uint64_t port, allowed;
    struct port_rule *next;
};

struct ruleset {                /* a ruleset's descriptor; and, frozen, a layer */
    int refs;
    uint64_t fs, net;           /* what it handles */
    uint64_t scoped;            /* the scopes (ABI 6): IPC to outside this layer refused */
    struct rule *rules;
    struct port_rule *ports;
};

struct lldomain {
    int refs;
    int n;
    struct ruleset *layer[MAX_LAYERS];
};

static void ruleset_put(struct ruleset *r)
{
    if (!r || --r->refs > 0)
        return;
    while (r->rules) {
        struct rule *x = r->rules;
        r->rules = x->next;
        inode_drop(x->ip);
        kfree(x);
    }
    while (r->ports) {
        struct port_rule *x = r->ports;
        r->ports = x->next;
        kfree(x);
    }
    kfree(r);
}

static void domain_put(struct lldomain *d)
{
    if (!d || --d->refs > 0)
        return;
    for (int i = 0; i < d->n; i++)
        ruleset_put(d->layer[i]);
    kfree(d);
}

void landlock_fork(struct proc *c, struct proc *p)
{
    c->landlock = p->landlock;
    if (c->landlock)
        c->landlock->refs++;
}

void landlock_release(struct proc *p)
{
    domain_put(p->landlock);
    p->landlock = 0;
}

void landlock_file_close(struct file *f)
{
    ruleset_put(f->priv);
    f->priv = 0;
}

/* ---- the syscalls ---- */

long sys_landlock_create_ruleset(unsigned long uattr, uint64_t size, uint32_t flags)
{
    if (flags == CREATE_RULESET_VERSION)
        return uattr || size ? -EINVAL : ABI_VERSION;
    if (flags)
        return -EINVAL;
    uint64_t a[3] = { 0, 0, 0 };        /* handled_access_fs, _net, scoped */
    if (size < 8)
        return -EINVAL;
    if (size > 4096)
        return -E2BIG;                  /* (Linux's copy_min_struct_from_user) */
    uint64_t n = size < sizeof a ? size : sizeof a;
    if (copy_from_user(a, uattr, n))
        return -EFAULT;
    for (uint64_t off = sizeof a; off < size; off++) {   /* (a larger struct: the rest zero) */
        uint8_t b;
        if (get_user(b, uattr + off))
            return -EFAULT;
        if (b)
            return -E2BIG;
    }
    if ((a[0] & ~FS_ALL) || (a[1] & ~NET_ALL) || (a[2] & ~SCOPE_ALL))
        return -EINVAL;
    if (!a[0] && !a[1] && !a[2])
        return -ENOMSG;
    struct ruleset *r = kzalloc(sizeof *r);
    if (!r)
        return -ENOMEM;
    r->refs = 1;
    r->fs = a[0];
    r->net = a[1];
    r->scoped = a[2];
    struct file *f = file_new(FILE_LANDLOCK, 0);
    if (!f) {
        kfree(r);
        return -ENOMEM;
    }
    f->priv = r;
    int fd = fd_install(f, 0, 1);       /* (close-on-exec) */
    if (fd < 0)
        file_close(f);
    return fd;
}

static struct ruleset *ruleset_of(long fd, long *err)
{
    struct file *f = fd_get(fd);
    *err = -EBADF;
    if (!f)
        return 0;
    *err = -EBADFD;
    return f->kind == FILE_LANDLOCK ? f->priv : 0;
}

long sys_landlock_add_rule(long rfd, int type, unsigned long uattr, uint32_t flags)
{
    if (flags)
        return -EINVAL;
    long err;
    struct ruleset *r = ruleset_of(rfd, &err);
    if (!r)
        return err;
    if (type == RULE_PATH_BENEATH) {
        uint8_t raw[12];                /* allowed_access, parent_fd: packed */
        if (copy_from_user(raw, uattr, sizeof raw))
            return -EFAULT;
        uint64_t allowed;
        int32_t pfd;
        memcpy(&allowed, raw, 8);
        memcpy(&pfd, raw + 8, 4);
        if (!allowed)
            return -ENOMSG;
        if (allowed & ~r->fs)
            return -EINVAL;             /* (only what the ruleset handles) */
        struct file *pf = fd_get_raw(pfd);
        if (!pf)
            return -EBADF;
        if (pf->kind != FILE_INODE || !pf->inode)
            return -EBADFD;
        struct inode *ip = pf->inode;
        if ((ip->mode & S_IFMT) != S_IFDIR && (allowed & ~FS_FILE))
            return -EINVAL;
        for (struct rule *x = r->rules; x; x = x->next)
            if (x->ip == ip) {
                x->allowed |= allowed;
                return 0;
            }
        struct rule *x = kzalloc(sizeof *x);
        if (!x)
            return -ENOMEM;
        inode_hold(ip);
        x->ip = ip;
        x->allowed = allowed;
        x->next = r->rules;
        r->rules = x;
        return 0;
    }
    if (type == RULE_NET_PORT) {
        uint64_t a[2];                  /* allowed_access, port */
        if (copy_from_user(a, uattr, sizeof a))
            return -EFAULT;
        if (!a[0])
            return -ENOMSG;
        if ((a[0] & ~r->net) || a[1] > 65535)
            return -EINVAL;
        for (struct port_rule *x = r->ports; x; x = x->next)
            if (x->port == a[1]) {
                x->allowed |= a[0];
                return 0;
            }
        struct port_rule *x = kzalloc(sizeof *x);
        if (!x)
            return -ENOMEM;
        x->port = a[1];
        x->allowed = a[0];
        x->next = r->ports;
        r->ports = x;
        return 0;
    }
    return -EINVAL;
}

/* a frozen copy of the ruleset: rules added later are not the layer's */
static struct ruleset *freeze(struct ruleset *r)
{
    struct ruleset *c = kzalloc(sizeof *c);
    if (!c)
        return 0;
    c->refs = 1;
    c->fs = r->fs;
    c->net = r->net;
    c->scoped = r->scoped;
    for (struct rule *x = r->rules; x; x = x->next) {
        struct rule *y = kzalloc(sizeof *y);
        if (!y) {
            ruleset_put(c);
            return 0;
        }
        *y = *x;
        inode_hold(y->ip);
        y->next = c->rules;
        c->rules = y;
    }
    for (struct port_rule *x = r->ports; x; x = x->next) {
        struct port_rule *y = kzalloc(sizeof *y);
        if (!y) {
            ruleset_put(c);
            return 0;
        }
        *y = *x;
        y->next = c->ports;
        c->ports = y;
    }
    return c;
}

long sys_landlock_restrict_self(long rfd, uint32_t flags)
{
    struct proc *p = current;
    if (flags)
        return -EINVAL;
    if (!p->no_new_privs && !capable(CAP_SYS_ADMIN))
        return -EPERM;
    long err;
    struct ruleset *r = ruleset_of(rfd, &err);
    if (!r)
        return err;
    struct lldomain *old = p->landlock;
    if (old && old->n >= MAX_LAYERS)
        return -E2BIG;
    struct lldomain *d = kzalloc(sizeof *d);
    if (!d)
        return -ENOMEM;
    struct ruleset *layer = freeze(r);
    if (!layer) {
        kfree(d);
        return -ENOMEM;
    }
    d->refs = 1;
    for (int i = 0; old && i < old->n; i++) {
        d->layer[d->n++] = old->layer[i];
        old->layer[i]->refs++;
    }
    d->layer[d->n++] = layer;
    domain_put(old);
    p->landlock = d;
    return 0;
}

/* ---- the checks ---- */

/* what each layer allows on the way from p up to the root: granted[i]
   for layer i, of the rights in want (stops early once every layer has
   all it needs) */
static void walk(struct lldomain *d, struct path p, uint64_t want, uint64_t *granted)
{
    for (int i = 0; i < d->n; i++)
        granted[i] = 0;
    if (!p.mnt)
        p.mnt = mount_find(p.ip);
    for (int guard = 0; p.ip && guard < 4096; guard++) {
        int done = 1;
        for (int i = 0; i < d->n; i++) {
            uint64_t need = want & d->layer[i]->fs;
            for (struct rule *x = d->layer[i]->rules; x; x = x->next)
                if (x->ip == p.ip)
                    granted[i] |= x->allowed;
            if ((granted[i] & need) != need)
                done = 0;
        }
        if (done)
            return;
        if (mount_up(&p))
            continue;                   /* (a mount's root: on to where it is mounted) */
        struct inode *up;
        if ((p.ip->mode & S_IFMT) != S_IFDIR)
            up = p.ip->dparent;
        else if (mount_is_top(p))
            return;
        else
            up = p.ip->parent;
        if (!up || up == p.ip)
            return;
        p.ip = up;
    }
}

/* 0, or -EACCES: some layer handles a right in want that nothing on the
   path from p up allows */
static int allowed_at(struct lldomain *d, struct path p, uint64_t want)
{
    uint64_t granted[MAX_LAYERS];
    walk(d, p, want, granted);
    for (int i = 0; i < d->n; i++) {
        uint64_t need = want & d->layer[i]->fs;
        if ((granted[i] & need) != need)
            return -EACCES;
    }
    return 0;
}

static int handles(struct lldomain *d, uint64_t want)
{
    for (int i = 0; i < d->n; i++)
        if (d->layer[i]->fs & want)
            return 1;
    return 0;
}

/* a change of the mount tree (mount, bind, remount, umount, move_mount,
   pivot_root): refused to any domain that handles file access, as Linux's
   sb_mount, sb_umount, sb_remount, move_mount and sb_pivotroot hooks do (a
   bind mount would otherwise put a path the rules never allowed under one
   they do) */
int landlock_mount(void)
{
    struct lldomain *d = current->landlock;
    return d && handles(d, FS_ALL) ? -EPERM : 0;
}

int landlock_path(struct path p, uint64_t want)
{
    struct lldomain *d = current->landlock;
    if (!d || !want || !handles(d, want))
        return 0;
    return allowed_at(d, p, want);
}

/* the directory where path's last part is made or removed */
static int parent_of(struct path dir, const char *path, struct path *out)
{
    struct inode *pd;
    if (fs_lookup_parent(dir, path, &pd) < 0)
        return -1;                      /* (the call itself says why) */
    out->ip = pd;
    out->mnt = 0;
    return 0;
}

int landlock_parent(struct path dir, const char *path, uint64_t want)
{
    struct lldomain *d = current->landlock;
    struct path pd;
    if (!d || !handles(d, want) || parent_of(dir, path, &pd) < 0)
        return 0;
    return allowed_at(d, pd, want);
}

uint64_t landlock_make_right(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFDIR:  return LL_MAKE_DIR;
    case S_IFCHR:  return LL_MAKE_CHAR;
    case S_IFBLK:  return LL_MAKE_BLOCK;
    case S_IFIFO:  return LL_MAKE_FIFO;
    case S_IFSOCK: return LL_MAKE_SOCK;
    case S_IFLNK:  return LL_MAKE_SYM;
    }
    return LL_MAKE_REG;
}

/* rename (exchange: both ways) or link of the file at odir/opath to
   ndir/npath: removed from one directory, made in the other; between two
   directories, refer on both sides and no right gained by the move */
int landlock_move(struct path odir, const char *opath, struct path ndir, const char *npath, int link,
                  int exchange)
{
    struct lldomain *d = current->landlock;
    if (!d || !handles(d, FS_ALL))
        return 0;
    struct path op, np, obj, tgt;
    if (parent_of(odir, opath, &op) < 0 || parent_of(ndir, npath, &np) < 0)
        return 0;
    if (fs_lookup_path_nofollow(odir, opath, &obj) < 0)
        return 0;
    int have_tgt = fs_lookup_path_nofollow(ndir, npath, &tgt) == 0;
    uint64_t make = landlock_make_right(obj.ip->mode);
    uint64_t rm = (obj.ip->mode & S_IFMT) == S_IFDIR ? LL_REMOVE_DIR : LL_REMOVE_FILE;
    uint64_t want_old = (link ? 0 : rm) | (exchange && have_tgt ? landlock_make_right(tgt.ip->mode) : 0);
    uint64_t want_new = make | (have_tgt ? ((tgt.ip->mode & S_IFMT) == S_IFDIR ? LL_REMOVE_DIR : LL_REMOVE_FILE) : 0);
    int r;
    if ((want_old && (r = allowed_at(d, op, want_old)) < 0) || (r = allowed_at(d, np, want_new)) < 0)
        return r;
    if (op.ip == np.ip)
        return 0;                       /* (the same directory: no reparenting) */
    for (int i = 0; i < d->n; i++)
        if (d->layer[i]->fs && !(d->layer[i]->fs & LL_REFER))
            return -EXDEV;              /* (a layer from before refer: never across) */
    uint64_t go[MAX_LAYERS], gn[MAX_LAYERS], gobj[MAX_LAYERS];
    walk(d, op, FS_ALL, go);
    walk(d, np, FS_ALL, gn);
    walk(d, obj, FS_ALL, gobj);         /* (its own rules travel with it) */
    for (int i = 0; i < d->n; i++) {
        uint64_t h = d->layer[i]->fs;
        if (!h)
            continue;                   /* (a layer handling no file access, TCP only: no say here) */
        if (!(go[i] & LL_REFER) || !(gn[i] & LL_REFER))
            return -EXDEV;
        /* what it would be allowed under the new parent, beyond what it has where it is */
        if ((gn[i] & h & ~gobj[i] & ~go[i]) & ~(uint64_t)LL_REFER)
            return -EACCES;
    }
    if (exchange && have_tgt) {
        uint64_t gt[MAX_LAYERS];
        walk(d, tgt, FS_ALL, gt);
        for (int i = 0; i < d->n; i++)
            if ((go[i] & d->layer[i]->fs & ~gt[i] & ~gn[i]) & ~(uint64_t)LL_REFER)
                return -EACCES;
    }
    return 0;
}

/* a TCP port bound or connected to */
int landlock_net(uint64_t right, uint16_t port)
{
    struct lldomain *d = current->landlock;
    if (!d)
        return 0;
    for (int i = 0; i < d->n; i++) {
        struct ruleset *l = d->layer[i];
        if (!(l->net & right))
            continue;
        uint64_t ok = 0;
        for (struct port_rule *x = l->ports; x; x = x->next)
            if (x->port == port)
                ok |= x->allowed;
        if (!(ok & right))
            return -EACCES;
    }
    return 0;
}

/* q's domain is the caller's or below it: the caller may trace q */
int landlock_may_trace(struct proc *q)
{
    struct lldomain *me = current->landlock, *it = q->landlock;
    if (!me || me == it)
        return 1;
    if (!it || it->n < me->n)
        return 0;
    for (int i = 0; i < me->n; i++)
        if (it->layer[i] != me->layer[i])
            return 0;
    return 1;
}

struct lldomain *landlock_hold(struct lldomain *d)
{
    if (d)
        d->refs++;
    return d;
}

void landlock_put(struct lldomain *d)
{
    domain_put(d);
}

/* the scopes (ABI 6): the caller's deepest layer with the scope must be a
   layer of the other side's domain too (at the same place: a domain holds
   its parent's layers first), else the other side is outside: Linux's
   domain_is_scoped */
static int scoped_out(struct lldomain *me, struct lldomain *it, uint64_t scope)
{
    if (!me)
        return 0;
    int k = -1;
    for (int i = 0; i < me->n; i++)
        if (me->layer[i]->scoped & scope)
            k = i;
    if (k < 0 || me == it)
        return 0;
    return !it || it->n <= k || it->layer[k] != me->layer[k];
}

/* connect or send to an abstract unix socket made by a process of domain server */
int landlock_scope_unix(struct lldomain *server)
{
    return scoped_out(current->landlock, server, LL_SCOPE_ABSTRACT_UNIX) ? -EPERM : 0;
}

/* a signal to q (its own thread group's always go, as Linux) */
int landlock_scope_signal(struct proc *q)
{
    if (q->tgid == current->tgid)
        return 0;
    return scoped_out(current->landlock, q->landlock, LL_SCOPE_SIGNAL) ? -EPERM : 0;
}
