/* Rainyday: overlayfs (ticket 0198): directories stacked, as Linux's. What
   is seen is the upper layer's, then the lower ones', the first that has a
   name; directories of one name are merged. Only the upper is written:
   something of a lower one is copied up before its first change, its
   directories first. A name removed that a lower layer has gets a whiteout
   in the upper (a 0:0 character device); a directory made where a lower one
   was is opaque (trusted.overlay.opaque=y; user.* with userxattr). The
   layers' format is Linux's: podman's and Docker's images and layers are
   read and written alike.

   An overlay inode (struct onode, its fsdata) names its real ones, held
   while it lives, and mirrors the attributes of the one on top; the data
   and its cached pages are the real file's alone. So an open file goes on
   with the copy once there is one (Linux's stays with the lower file).

   What Linux does and this does not: redirect_dir (renaming a directory a
   lower layer has is EXDEV, as Linux's default: mv copies), metacopy,
   index and nfs_export (asked for: EINVAL); a lower file's other hard links
   stay with the old one after a copy-up, as Linux's without index.

   One lock per overlay (it sleeps: the layers' disks do) for all that
   changes names or layers; reads and writes of data go without. */
#include <stdint.h>
#include "overlay.h"
#include "../mm.h"
#include "../proc.h"
#include "../kmalloc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"

uint32_t fs_new_dev(void);

#define MAX_LAYERS 500                  /* (Linux's) */
#define COPY_BUF   65536

struct ovl {
    struct ovl *next;
    struct inode *upper, *work;         /* 0: read-only */
    struct inode **lower;
    int nlower;
    int userx;                          /* user.overlay.* */
    uint32_t dev;
    uint64_t next_ino;
    uint32_t seq;                       /* names in work */
    struct onode *all;
    struct proc *holder;                /* the lock */
    int depth;
    char *opts;                         /* as mounted, for mountinfo */
};

struct kid {                            /* a name looked up already */
    struct kid *next;
    struct onode *n;
    size_t len;
    char name[];
};

struct onode {
    struct onode *next, **pprev;        /* in its overlay's all */
    struct ovl *o;
    struct inode *ip;
    struct inode *up;                   /* in the upper layer, or 0 */
    struct inode **low;                 /* a directory's lower ones, top first; else at most one */
    int nlow;
    struct kid *kids;
};

static struct ovl *ovls;
static struct fs_ops ovl_ops;
static int ovl_lookup(struct inode *dir, const char *name, size_t len, struct inode **out);
static int ovl_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode);

static struct onode *node(struct inode *ip) { return ip->fsdata; }
/* the one on top (0: a removed directory's) */
static struct inode *real(struct onode *n) { return n->up ? n->up : n->nlow ? n->low[0] : 0; }
static int is_dir(const struct inode *ip) { return (ip->mode & S_IFMT) == S_IFDIR; }
static int whiteout(const struct inode *ip) { return (ip->mode & S_IFMT) == S_IFCHR && ip->rdev == 0; }

static void lock(struct ovl *o)
{
    while (o->holder && o->holder != current)
        sleep_nointr(o);
    o->holder = current;
    o->depth++;
}

static void unlock(struct ovl *o)
{
    if (--o->depth == 0) {
        o->holder = 0;
        wakeup(o);
    }
}

/* ---- nodes ---- */

static const char *opaque_name(struct ovl *o)
{
    return o->userx ? "user.overlay.opaque" : "trusted.overlay.opaque";
}

static int opaque(struct ovl *o, struct inode *dir)
{
    char v[4];
    return xattr_get_kernel(dir, opaque_name(o), v, sizeof v) >= 1 && v[0] == 'y';
}

/* the attributes, from the real one on top */
static void mirror(struct onode *n)
{
    struct inode *ip = n->ip, *r = real(n);
    if (!r)
        return;
    ip->mode = r->mode;
    ip->uid = r->uid, ip->gid = r->gid;
    ip->size = r->size;
    ip->rdev = r->rdev;
    ip->blocks = r->ops ? r->blocks : fs_resident(r) * (PAGE_SIZE / 512);
    ip->atime = r->atime, ip->mtime = r->mtime, ip->ctime = r->ctime;
    ip->atime_ns = r->atime_ns, ip->mtime_ns = r->mtime_ns, ip->ctime_ns = r->ctime_ns;
    ip->nlink = is_dir(r) || !n->up ? 1 : r->nlink;     /* (a merged directory's: 1, as Linux) */
}

static void attrs_to(struct inode *r, const struct inode *ip)
{
    r->mode = (r->mode & S_IFMT) | (ip->mode & 07777);
    r->uid = ip->uid, r->gid = ip->gid;
    r->atime = ip->atime, r->mtime = ip->mtime, r->ctime = ip->ctime;
    r->atime_ns = ip->atime_ns, r->mtime_ns = ip->mtime_ns, r->ctime_ns = ip->ctime_ns;
    if (r->ops && r->ops->changed)
        r->ops->changed(r);
}

static struct onode *node_new(struct ovl *o, struct inode *up, struct inode **low, int nlow)
{
    struct inode *ip = kzalloc(sizeof *ip);
    struct onode *n = kzalloc(sizeof *n);
    if (n && nlow)
        n->low = kmalloc((uint64_t)nlow * sizeof *low);
    if (!ip || !n || (nlow && !n->low)) {
        kfree(ip);
        kfree(n);
        return 0;
    }
    n->o = o;
    n->ip = ip;
    n->up = up;
    n->nlow = nlow;
    if (up)
        inode_hold(up);
    for (int i = 0; i < nlow; i++)
        inode_hold(n->low[i] = low[i]);
    ip->fsdata = n;
    ip->ops = &ovl_ops;
    ip->sb = o;
    ip->dev = o->dev;
    ip->ino = ++o->next_ino;
    ip->heap = 1;
    mirror(n);
    if (is_dir(ip)) {
        ip->dyn_lookup = ovl_lookup;
        ip->dyn_next = ovl_next;
    } else if (real(n)->link) {
        ip->link = kstrdup(real(n)->link);
    }
    n->next = o->all;
    n->pprev = &o->all;
    if (o->all)
        o->all->pprev = &n->next;
    o->all = n;
    return n;
}

/* its real ones let go: a removed directory has none (who is in it still
   finds it empty), nor has an inode about to be freed */
static void layers_drop(struct onode *n)
{
    struct inode *up = n->up, **low = n->low;
    int nlow = n->nlow;
    n->up = 0, n->low = 0, n->nlow = 0;
    if (up)
        inode_drop(up);
    for (int i = 0; i < nlow; i++)
        inode_drop(low[i]);
    kfree(low);
}

static void node_end(struct onode *n)
{
    if (!n->pprev)
        return;
    *n->pprev = n->next;
    if (n->next)
        n->next->pprev = n->pprev;
    n->pprev = 0;
    layers_drop(n);
}

/* no name left: gone now, or at its last close. (A directory's inode stays
   until the unmount: it may be someone's working directory) */
static void ovl_released(struct inode *ip)
{
    if (ip->nlink || ip->opens || ip->execs || ip->mountpoint)
        return;
    if (is_dir(ip))
        layers_drop(node(ip));
    else
        node_end(node(ip));
}

static struct kid **kid_slot(struct onode *d, const char *name, size_t len)
{
    struct kid **k = &d->kids;
    while (*k && ((*k)->len != len || memcmp((*k)->name, name, len) != 0))
        k = &(*k)->next;
    return k;
}

static void kid_del(struct onode *d, const char *name, size_t len)
{
    struct kid **s = kid_slot(d, name, len), *k = *s;
    if (k) {
        *s = k->next;
        kfree(k);
    }
}

/* n is name in d: found by it from now on, and named by it in paths */
static int kid_add(struct onode *d, const char *name, size_t len, struct onode *n)
{
    struct kid *k = kmalloc(sizeof *k + len + 1);
    char *copy = kmalloc(len + 1);
    if (!k || !copy) {
        kfree(k);
        kfree(copy);
        return -ENOMEM;
    }
    memcpy(k->name, name, len);
    k->name[len] = 0;
    memcpy(copy, k->name, len + 1);
    k->len = len;
    k->n = n;
    k->next = d->kids;
    d->kids = k;
    kfree(n->ip->dname);
    n->ip->dname = copy;
    n->ip->dparent = d->ip;
    if (is_dir(n->ip))
        n->ip->parent = d->ip;
    return 0;
}

/* does a lower layer show name in d? */
static int lower_has(struct onode *d, const char *name, size_t len)
{
    struct inode *r;
    for (int i = 0; i < d->nlow; i++)
        if (fs_ll_lookup(d->low[i], name, len, &r) == 0)
            return !whiteout(r);
    return 0;
}

static int lookup(struct onode *d, const char *name, size_t len, struct onode **out)
{
    struct ovl *o = d->o;
    struct kid *k = *kid_slot(d, name, len);
    if (k) {
        *out = k->n;
        return 0;
    }
    struct inode *up = 0, *r, **low = 0;
    int nlow = 0, stop = 0, e;
    if (d->up) {
        e = fs_ll_lookup(d->up, name, len, &r);
        if (e < 0 && e != -ENOENT)
            return e;
        if (e == 0) {
            if (whiteout(r))
                return -ENOENT;
            up = r;
            stop = !is_dir(r) || opaque(o, r);
        }
    }
    if (!stop && d->nlow && !(low = kmalloc((uint64_t)d->nlow * sizeof *low)))
        return -ENOMEM;
    for (int i = 0; i < d->nlow && !stop; i++) {
        e = fs_ll_lookup(d->low[i], name, len, &r);
        if (e == -ENOENT)
            continue;
        if (e < 0) {
            kfree(low);
            return e;
        }
        if (whiteout(r) || (!is_dir(r) && (up || nlow)))
            break;                      /* (a file under a directory: hidden by it) */
        low[nlow++] = r;
        stop = !is_dir(r) || opaque(o, r);
    }
    if (!up && !nlow) {
        kfree(low);
        return -ENOENT;
    }
    struct onode *n = 0;
    if (up && !is_dir(up) && up->nlink > 1)     /* (another name of one known already) */
        for (n = o->all; n && n->up != up; n = n->next)
            ;
    if (!n)
        n = node_new(o, up, low, nlow);
    kfree(low);
    if (!n)
        return -ENOMEM;
    if ((e = kid_add(d, name, len, n)) < 0)
        return e;                       /* (the node stays, unnamed, until the unmount) */
    *out = n;
    return 0;
}

static int ovl_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    struct onode *d = node(dir), *n;
    struct kid *k = *kid_slot(d, name, len);
    if (k) {
        *out = k->n->ip;
        return 0;
    }
    lock(d->o);
    int r = lookup(d, name, len, &n);
    unlock(d->o);
    if (r == 0)
        *out = n->ip;
    return r;
}

/* ---- listing: made whole into f->gen when read from its start ---- */

struct lent {
    uint64_t ino;
    uint32_t mode;
    uint32_t len;                       /* the name's, which follows; the next one 8-aligned */
};

/* the names of a real directory, each once: 1 and what it is, or 0 */
struct reader { struct file f; uint64_t pos; };
static int real_next(struct reader *rd, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    if (rd->f.inode->dyn_next)
        return rd->f.inode->dyn_next(&rd->f, &rd->pos, name, n, ino, mode);
    return fs_ll_next(rd->f.inode, &rd->pos, name, n, ino, mode);
}

static int list(struct onode *d, char **out, uint32_t *outlen)
{
    char *buf = 0, name[256];
    uint32_t len = 0, cap = 0;
    int first = d->up ? -1 : 0, err = 0;
    for (int i = first; i < d->nlow && !err; i++) {
        struct reader *rd = kzalloc(sizeof *rd);
        if (!rd) {
            err = -ENOMEM;
            break;
        }
        rd->f.inode = i < 0 ? d->up : d->low[i];
        uint64_t ino;
        uint32_t mode;
        while ((err = real_next(rd, name, sizeof name, &ino, &mode)) > 0) {
            struct inode *r;
            size_t k = strlen(name);
            int hidden = 0;
            for (int j = first; j < i && !hidden; j++)
                hidden = fs_ll_lookup(j < 0 ? d->up : d->low[j], name, k, &r) == 0;
            if (hidden || ((mode & S_IFMT) == S_IFCHR && fs_ll_lookup(rd->f.inode, name, k, &r) == 0 && whiteout(r)))
                continue;
            uint32_t sz = (uint32_t)((sizeof(struct lent) + k + 1 + 7) & ~7ul);
            if (len + sz > cap) {
                uint32_t c = cap ? cap * 2 : 4096;
                char *b = krealloc(buf, c);
                if (!b) {
                    err = -ENOMEM;
                    break;
                }
                buf = b, cap = c;
            }
            struct lent *e = (struct lent *)(buf + len);
            struct kid *known = *kid_slot(d, name, k);
            e->ino = known ? known->n->ip->ino : ino;
            e->mode = mode;
            e->len = (uint32_t)k;
            memcpy(e + 1, name, k + 1);
            len += sz;
        }
        kfree(rd->f.gen);
        kfree(rd);
    }
    if (err < 0) {
        kfree(buf);
        return err;
    }
    *out = buf;
    *outlen = len;
    return 0;
}

static int ovl_next(struct file *f, uint64_t *posp, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    struct onode *d = node(f->inode);
    if (*posp == 0 || !f->gen) {
        char *b;
        uint32_t len;
        lock(d->o);
        int r = list(d, &b, &len);
        unlock(d->o);
        if (r < 0)
            return r;
        kfree(f->gen);
        f->gen = b;
        f->gen_len = len;
    }
    uint64_t pos = (*posp + 7) & ~7ULL;
    if (!f->gen || pos >= f->gen_len || f->gen_len - pos < sizeof(struct lent))
        return 0;
    struct lent *e = (struct lent *)(f->gen + pos);
    uint64_t sz = (sizeof *e + (uint64_t)e->len + 1 + 7) & ~7ull;
    if (e->len > 255 || sz > f->gen_len - pos)
        return 0;                       /* (an lseek's place may be any) */
    size_t k = e->len < n - 1 ? e->len : n - 1;
    memcpy(name, e + 1, k);
    name[k] = 0;
    *ino = e->ino;
    *mode = e->mode & S_IFMT;
    *posp = pos + sz;
    return 1;
}

static int empty(struct onode *d)
{
    char *b;
    uint32_t len;
    int r = list(d, &b, &len);
    if (r < 0)
        return r;
    kfree(b);
    return len == 0;
}

/* ---- copying up ---- */

static int hidden_xattr(const char *name)
{
    return memcmp(name, "trusted.overlay.", 16) == 0 || memcmp(name, "user.overlay.", 13) == 0;
}

static int copy_xattrs(struct inode *from, struct inode *to)
{
    char *names = kzalloc(65536 + 16), *val = kmalloc(65536);
    int err = names && val ? 0 : -ENOMEM;
    long n = err ? 0 : xattr_list_kernel(from, names, 65536);
    for (long at = 0; at < n && !err; at += (long)strlen(names + at) + 1) {
        const char *nm = names + at;
        if (hidden_xattr(nm))
            continue;
        long k = xattr_get_kernel(from, nm, val, 65536);
        if (k >= 0)
            err = xattr_store(to, nm, val, (size_t)k);
        if (err == -EOPNOTSUPP)
            err = 0;                    /* (a layer that keeps none) */
    }
    kfree(names);
    kfree(val);
    return err;
}

static int copy_data(struct inode *from, struct inode *to, uint64_t size)
{
    char *buf = kmalloc(COPY_BUF);
    if (!buf)
        return -ENOMEM;
    int err = 0;
    for (uint64_t at = 0; at < size && !err;) {
        int64_t d = fs_seek_data(from, at, 0);
        if (d < 0)
            break;                      /* (a hole to the end) */
        if ((uint64_t)d > at)
            at = (uint64_t)d;
        uint64_t k = size > at ? size - at : 0;
        if (!k)
            break;
        long r = fs_read(from, at, buf, k < COPY_BUF ? k : COPY_BUF);
        if (r <= 0) {
            err = r < 0 ? (int)r : 0;
            break;
        }
        long w = fs_write(to, at, buf, (uint64_t)r);
        err = w < 0 ? (int)w : w < r ? -ENOSPC : 0;
        at += (uint64_t)r;
    }
    kfree(buf);
    if (!err && to->size != size)
        err = fs_truncate(to, size);    /* (a hole at the end) */
    return err;
}

static size_t work_name(struct ovl *o, char *b, size_t n)
{
    return (size_t)ksnprintf(b, n, "#%u", ++o->seq);
}

/* n has an upper one: made in work, whole, then moved to its place. size:
   how much of a file's data is wanted. Called with the lock */
static int copy_up(struct onode *n, uint64_t size)
{
    struct ovl *o = n->o;
    struct inode *ip = n->ip, *from, *to;
    if (n->up)
        return 0;
    if (!o->upper)
        return -EROFS;
    if (!ip->dparent || !ip->dname || !ip->nlink)
        return is_dir(ip) ? -ENOENT : -ESTALE;  /* (removed while open, never copied) */
    struct onode *d = node(ip->dparent);
    int r = copy_up(d, 0);
    if (r < 0)
        return r;
    from = n->low[0];
    char tmp[24];
    size_t tl = work_name(o, tmp, sizeof tmp);
    if ((r = fs_ll_create(o->work, tmp, tl, from->mode, from->rdev, from->link, &to)) < 0)
        return r;
    inode_hold(to);
    if ((from->mode & S_IFMT) == S_IFREG)
        r = copy_data(from, to, size < from->size ? size : from->size);
    if (r == 0)
        r = copy_xattrs(from, to);
    if (r == 0) {
        attrs_to(to, from);
        r = fs_ll_rename(o->work, tmp, tl, d->up, ip->dname, strlen(ip->dname));
    }
    if (r < 0) {
        fs_ll_unlink(o->work, tmp, tl, is_dir(from));
        inode_drop(to);
        return r;
    }
    n->up = to;                         /* (held above; the lower ones stay: a directory's are merged) */
    ip->blocks = to->ops ? to->blocks : fs_resident(to) * (PAGE_SIZE / 512);
    return 0;
}

static int up_for_change(struct inode *ip, uint64_t size)
{
    struct onode *n = node(ip);
    if (n->up)
        return 0;
    lock(n->o);
    int r = copy_up(n, size);
    unlock(n->o);
    return r;
}

/* ---- names ---- */

static int make_whiteout(struct onode *d, const char *name, size_t len)
{
    struct inode *w;
    return fs_ll_create(d->up, name, len, S_IFCHR, 0, 0, &w);
}

/* name's whiteout in d's upper, if there is one, gone: 1 there was */
static int drop_whiteout(struct onode *d, const char *name, size_t len)
{
    struct inode *w;
    if (fs_ll_lookup(d->up, name, len, &w) < 0 || !whiteout(w))
        return 0;
    int r = fs_ll_unlink(d->up, name, len, 0);
    return r < 0 ? r : 1;
}

/* an upper directory that shows nothing: the whiteouts in it gone, so that
   it can be */
static int clear_whiteouts(struct inode *up)
{
    char name[256];
    uint64_t ino;
    uint32_t mode;
    for (;;) {
        struct reader *rd = kzalloc(sizeof *rd);
        if (!rd)
            return -ENOMEM;
        rd->f.inode = up;
        int r = real_next(rd, name, sizeof name, &ino, &mode);
        kfree(rd->f.gen);
        kfree(rd);
        if (r <= 0)
            return r;
        struct inode *w;
        size_t len = strlen(name);
        if ((r = fs_ll_lookup(up, name, len, &w)) < 0)
            return r;
        if (!whiteout(w))
            return -ENOTEMPTY;
        if ((r = fs_ll_unlink(up, name, len, 0)) < 0)
            return r;
    }
}

static int set_opaque(struct ovl *o, struct inode *up)
{
    return xattr_store(up, opaque_name(o), "y", 1);
}

static int do_create(struct onode *d, const char *name, size_t len, uint32_t mode, uint32_t rdev, const char *link,
                     struct inode **out)
{
    struct ovl *o = d->o;
    struct inode *up;
    char tmp[24];
    int r = copy_up(d, 0);
    if (r < 0)
        return r;
    if ((mode & S_IFMT) == S_IFCHR && rdev == 0)
        return -EPERM;                  /* (a whiteout is not a program's to make, as Linux) */
    size_t tl = work_name(o, tmp, sizeof tmp);
    if ((r = fs_ll_create(o->work, tmp, tl, mode, rdev, link, &up)) < 0)
        return r;
    int dir = (mode & S_IFMT) == S_IFDIR;
    if (dir && d->nlow && lower_has(d, name, len))
        r = set_opaque(o, up);
    int w = 0;
    if (r == 0 && (w = drop_whiteout(d, name, len)) < 0)
        r = w;
    if (r == 0 && (r = fs_ll_rename(o->work, tmp, tl, d->up, name, len)) < 0 && w > 0)
        make_whiteout(d, name, len);
    if (r < 0) {
        fs_ll_unlink(o->work, tmp, tl, dir);
        return r;
    }
    struct onode *n = node_new(o, up, 0, 0);
    if (!n || (r = kid_add(d, name, len, n)) < 0)
        return -ENOMEM;
    mirror(d);
    *out = n->ip;
    return 0;
}

static int ovl_create(struct inode *dir, const char *name, size_t len, uint32_t mode, uint32_t rdev, const char *link,
                      struct inode **out)
{
    struct ovl *o = dir->sb;
    lock(o);
    struct onode *n;
    int r = lookup(node(dir), name, len, &n);   /* (made while this waited?) */
    r = r == 0 ? -EEXIST : r != -ENOENT ? r : do_create(node(dir), name, len, mode, rdev, link, out);
    unlock(o);
    return r;
}

/* n's name in d is gone from the upper layer: one fewer */
static void unnamed(struct onode *n)
{
    n->ip->nlink = is_dir(n->ip) || !n->up ? 0 : n->up->nlink;
    ovl_released(n->ip);
}

static int do_unlink(struct onode *d, const char *name, size_t len, int isdir)
{
    struct onode *n;
    int r = lookup(d, name, len, &n);
    if (r < 0)
        return r;
    if (isdir && (r = empty(n)) <= 0)
        return r < 0 ? r : -ENOTEMPTY;
    if ((r = copy_up(d, 0)) < 0)
        return r;
    if (n->up) {
        if (isdir && (r = clear_whiteouts(n->up)) < 0)
            return r;
        if ((r = fs_ll_unlink(d->up, name, len, isdir)) < 0)
            return r;
    }
    if (lower_has(d, name, len) && (r = make_whiteout(d, name, len)) < 0)
        kprintf("overlay: no whiteout for a removed name: %d\n", r);    /* (the disk is full: the lower one shows again) */
    kid_del(d, name, len);
    unnamed(n);
    mirror(d);
    return r;
}

static int ovl_unlink(struct inode *dir, const char *name, size_t len, int isdir)
{
    struct ovl *o = dir->sb;
    lock(o);
    int r = do_unlink(node(dir), name, len, isdir);
    unlock(o);
    return r;
}

static int do_link(struct onode *d, const char *name, size_t len, struct onode *n)
{
    int r, w;
    if ((r = copy_up(n, ~0ull)) < 0 || (r = copy_up(d, 0)) < 0)
        return r;
    if ((w = drop_whiteout(d, name, len)) < 0)
        return w;
    if ((r = fs_ll_link(d->up, name, len, n->up)) < 0) {
        if (w)
            make_whiteout(d, name, len);
        return r;
    }
    n->ip->nlink = n->up->nlink;
    mirror(d);
    return kid_add(d, name, len, n);
}

static int ovl_link(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    struct ovl *o = dir->sb;
    lock(o);
    int r = do_link(node(dir), name, len, node(ip));
    unlock(o);
    return r;
}

static int do_rename(struct onode *od, const char *on, size_t ol, struct onode *nd, const char *nn, size_t nl)
{
    struct onode *n, *t = 0;
    int r = lookup(od, on, ol, &n);
    if (r < 0)
        return r;
    int dir = is_dir(n->ip);
    if (dir && (n->nlow || !n->up))
        return -EXDEV;                  /* (a lower layer has it: mv copies; Linux's without redirect_dir) */
    if ((r = lookup(nd, nn, nl, &t)) < 0 && r != -ENOENT)
        return r;
    if (r < 0)
        t = 0;
    if (t == n)
        return 0;
    if (t && dir && !is_dir(t->ip))
        return -ENOTDIR;
    if (t && !dir && is_dir(t->ip))
        return -EISDIR;
    if (t && dir && (r = empty(t)) <= 0)
        return r < 0 ? r : -ENOTEMPTY;
    if ((r = copy_up(n, ~0ull)) < 0 || (r = copy_up(od, 0)) < 0 || (r = copy_up(nd, 0)) < 0)
        return r;
    if (dir && lower_has(nd, nn, nl) && (r = set_opaque(n->o, n->up)) < 0)
        return r;
    if (t && dir && t->up && (r = clear_whiteouts(t->up)) < 0)
        return r;
    int w = drop_whiteout(nd, nn, nl);
    if (w < 0)
        return w;
    if ((r = fs_ll_rename(od->up, on, ol, nd->up, nn, nl)) < 0) {
        if (w)
            make_whiteout(nd, nn, nl);
        return r;
    }
    if (lower_has(od, on, ol) && make_whiteout(od, on, ol) < 0)
        kprintf("overlay: no whiteout for a renamed file\n");
    kid_del(od, on, ol);
    kid_del(nd, nn, nl);
    if (t)
        unnamed(t);
    mirror(od);
    mirror(nd);
    return kid_add(nd, nn, nl, n);
}

static int ovl_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir, const char *nname,
                      size_t nlen)
{
    struct ovl *o = odir->sb;
    lock(o);
    int r = do_rename(node(odir), oname, olen, node(ndir), nname, nlen);
    unlock(o);
    return r;
}

/* ---- data and attributes: the real one's ---- */

static long ovl_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
    return fs_read(real(node(ip)), off, buf, n);
}

/* the data changed: size and times as the real file has them now */
static void data_changed(struct inode *ip)
{
    struct inode *up = node(ip)->up;
    if (!up->ops)
        fs_stamp(up, FS_MTIME | FS_CTIME);
    ip->size = up->size;
    ip->blocks = up->ops ? up->blocks : fs_resident(up) * (PAGE_SIZE / 512);
    ip->mtime = up->mtime, ip->mtime_ns = up->mtime_ns;
    ip->ctime = up->ctime, ip->ctime_ns = up->ctime_ns;
}

static long ovl_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    int r = up_for_change(ip, ~0ull);
    if (r < 0)
        return r;
    long w = fs_write(node(ip)->up, off, buf, n);
    data_changed(ip);
    return w;
}

static int ovl_truncate(struct inode *ip, uint64_t size)
{
    int r = up_for_change(ip, size);
    if (r < 0)
        return r;
    r = fs_truncate(node(ip)->up, size);
    data_changed(ip);
    return r;
}

static int ovl_punch(struct inode *ip, uint64_t off, uint64_t len, int zero_range)
{
    int r = up_for_change(ip, ~0ull);
    if (r < 0)
        return r;
    r = fs_punch(node(ip)->up, off, len, zero_range);
    data_changed(ip);
    return r;
}

static int64_t ovl_seek_data(struct inode *ip, uint64_t off, int hole)
{
    return fs_seek_data(real(node(ip)), off, hole);
}

static int ovl_opened(struct inode *ip, int write)
{
    return write ? up_for_change(ip, ~0ull) : 0;
}

static void ovl_changed(struct inode *ip)
{
    struct onode *n = node(ip);
    if (up_for_change(ip, ~0ull) == 0)
        attrs_to(n->up, ip);
    else if (n->pprev && ip->nlink)
        mirror(n);                      /* (it could not be: what is there still holds) */
}

static int ovl_getpage(struct inode *ip, uint64_t index, uint64_t *pa)
{
    struct inode *r = real(node(ip));
    return fs_page(r, index, pa, !r->ops);
}

static int ovl_writeback(struct inode *ip)
{
    struct inode *up = node(ip)->up;
    return up ? fs_writeback(up) : 0;
}

static int ovl_writepage(struct inode *ip, uint64_t index)
{
    struct inode *up = node(ip)->up;
    return up ? fs_writepage(up, index) : 0;
}

/* a mapping's write marked on the upper file, whose pages they are (never
   a lower one: nothing may write a lower layer; none yet: on this inode) */
static struct inode *ovl_backing(struct inode *ip)
{
    struct onode *n = node(ip);
    return n->up;                       /* (real() is the upper whenever there is one) */
}

static int ovl_fsync(struct inode *ip, int datasync)
{
    struct inode *up = node(ip)->up;
    return up && up->ops && up->ops->fsync ? up->ops->fsync(up, datasync) : 0;
}

static long ovl_fiemap(struct inode *ip, uint64_t start, uint64_t len, struct fs_extent *out, uint32_t max, int *last)
{
    struct inode *r = real(node(ip));
    return r->ops && r->ops->fiemap ? r->ops->fiemap(r, start, len, out, max, last) : -EOPNOTSUPP;
}

static long ovl_getxattr(struct inode *ip, const char *name, void *buf, size_t size)
{
    struct inode *r = real(node(ip));
    return hidden_xattr(name) ? -EOPNOTSUPP : r ? xattr_get_kernel(r, name, buf, size) : -ENODATA;
}

static int ovl_setxattr(struct inode *ip, const char *name, const void *val, size_t size, int flags)
{
    if (hidden_xattr(name))
        return -EOPNOTSUPP;
    if (!real(node(ip)))
        return -ENOENT;
    long has = xattr_get_kernel(real(node(ip)), name, 0, 0);
    if (has < 0 && has != -ENODATA)
        return (int)has;
    if (has >= 0 && val && (flags & 1 /* XATTR_CREATE */))
        return -EEXIST;
    if (has < 0 && (!val || (flags & 2 /* XATTR_REPLACE */)))
        return -ENODATA;
    int r = up_for_change(ip, ~0ull);
    return r < 0 ? r : xattr_store(node(ip)->up, name, val, size);
}

static long ovl_listxattr(struct inode *ip, char *buf, size_t size)
{
    char *all = real(node(ip)) ? kzalloc(65536 + 16) : 0;
    if (!all)
        return real(node(ip)) ? -ENOMEM : 0;
    long n = xattr_list_kernel(real(node(ip)), all, 65536), len = 0;
    for (long at = 0; at < n;) {
        long k = (long)strlen(all + at) + 1;
        if (!hidden_xattr(all + at)) {
            if (size && (size_t)(len + k) > size) {
                len = -ERANGE;
                break;
            }
            if (size)
                memcpy(buf + len, all + at, (size_t)k);
            len += k;
        }
        at += k;
    }
    kfree(all);
    return n < 0 ? n : len;
}

static struct fs_ops ovl_ops = {
    .create = ovl_create,
    .unlink = ovl_unlink,
    .link = ovl_link,
    .rename = ovl_rename,
    .read = ovl_read,
    .seek_data = ovl_seek_data,
    .write = ovl_write,
    .truncate = ovl_truncate,
    .punch = ovl_punch,
    .getxattr = ovl_getxattr,
    .setxattr = ovl_setxattr,
    .listxattr = ovl_listxattr,
    .changed = ovl_changed,
    .released = ovl_released,
    .opened = ovl_opened,
    .fsync = ovl_fsync,
    .getpage = ovl_getpage,
    .writeback = ovl_writeback,
    .writepage = ovl_writepage,
    .backing = ovl_backing,
    .fiemap = ovl_fiemap,
    .tmpfile = 1,
};

/* ---- mounting ---- */

/* a layer: a directory of a filesystem with files of its own (not /proc's) */
static int layer(const char *path, struct path *p)
{
    int r = fs_lookup_path(current->cwd, path, p);
    if (r < 0)
        return r;
    if (!is_dir(p->ip))
        return -ENOTDIR;
    return !p->ip->ops && (p->ip->dyn_lookup || p->ip->cg) ? -EINVAL : 0;
}

/* the next piece of *s up to sep into out ("\x" is x); 0 at the end */
static int piece(const char **s, char sep, char *out, size_t n)
{
    size_t k = 0;
    const char *p = *s;
    if (!p)
        return 0;
    for (; *p && *p != sep; p++) {
        if (*p == '\\' && p[1] && sep == ':')
            p++;
        else if (*p == '\\' && p[1] && k < n - 1)
            out[k++] = *p++;            /* (kept for the pieces of this one) */
        if (k < n - 1)
            out[k++] = *p;
    }
    out[k] = 0;
    *s = *p ? p + 1 : 0;
    return 1;
}

static int add_lower(struct ovl *o, const char *path)
{
    struct path p;
    if (!*path || o->nlower == MAX_LAYERS)
        return -EINVAL;
    int r = layer(path, &p);
    if (r < 0)
        return r;
    struct inode **l = krealloc(o->lower, (uint64_t)(o->nlower + 1) * sizeof *l);
    if (!l)
        return -ENOMEM;
    o->lower = l;
    inode_hold(l[o->nlower++] = p.ip);
    return 0;
}

static int off_value(const char *v)
{
    return strcmp(v, "off") == 0 || strcmp(v, "nofollow") == 0;
}

/* what an unmount in between left in the work directory */
static void work_clean(struct inode *work)
{
    char name[256];
    uint64_t ino;
    uint32_t mode;
    for (int n = 0; n < 65536; n++) {
        struct reader *rd = kzalloc(sizeof *rd);
        if (!rd)
            return;
        rd->f.inode = work;
        int r = real_next(rd, name, sizeof name, &ino, &mode);
        kfree(rd->f.gen);
        kfree(rd);
        if (r <= 0 || fs_ll_unlink(work, name, strlen(name), (mode & S_IFMT) == S_IFDIR) < 0)
            return;
    }
}

static int parse(struct ovl *o, const char *opts, int *ro)
{
    struct path up = { 0, 0 }, work = { 0, 0 };
    char *one = kmalloc(4096), *path = kmalloc(4096);
    int r = one && path ? 0 : -ENOMEM;
    const char *s = opts;
    while (r == 0 && piece(&s, ',', one, 4096)) {
        char *v = one;
        while (*v && *v != '=')
            v++;
        if (*v)
            *v++ = 0;
        if (!*one)
            continue;
        if (strcmp(one, "lowerdir") == 0) {
            const char *l = v;
            while (r == 0 && piece(&l, ':', path, 4096))
                r = add_lower(o, path);
        } else if (strcmp(one, "lowerdir+") == 0) {
            r = add_lower(o, v);
        } else if (strcmp(one, "upperdir") == 0 || strcmp(one, "workdir") == 0) {
            const char *l = v;
            r = piece(&l, 0, path, 4096) ? layer(path, one[0] == 'u' ? &up : &work) : -EINVAL;
        } else if (strcmp(one, "userxattr") == 0) {
            o->userx = 1;
        } else if (strcmp(one, "index") == 0 || strcmp(one, "metacopy") == 0 || strcmp(one, "redirect_dir") == 0 ||
                   strcmp(one, "nfs_export") == 0 || strcmp(one, "xino") == 0) {
            r = off_value(v) || (one[0] == 'x' && strcmp(v, "auto") == 0) ? 0 : -EINVAL;
        } else if (strcmp(one, "volatile") != 0) {
            r = -EINVAL;
        }
    }
    kfree(one);
    kfree(path);
    if (r < 0)
        return r;
    if (!o->nlower || (up.ip && !work.ip))
        return -EINVAL;
    if (!up.ip) {
        *ro = 1;
        return 0;
    }
    if (up.ip->dev != work.ip->dev || up.ip->sb != work.ip->sb || fs_is_ancestor(up.ip, work.ip) ||
        fs_is_ancestor(work.ip, up.ip))
        return -EINVAL;                 /* (one filesystem, neither in the other: files are renamed over) */
    if (mount_flags(up.mnt) & 1 /* MNT_RDONLY */) {
        *ro = 1;
        inode_hold(o->upper = up.ip);   /* (shown, not written) */
        return 0;
    }
    struct inode *w;
    r = fs_ll_lookup(work.ip, "work", 4, &w);
    if (r == -ENOENT)
        r = fs_ll_create(work.ip, "work", 4, S_IFDIR, 0, 0, &w);
    if (r < 0)
        return r;
    if (!is_dir(w))
        return -EINVAL;
    inode_hold(o->upper = up.ip);
    inode_hold(o->work = w);
    work_clean(w);
    return 0;
}

static void ovl_free(struct ovl *o)
{
    for (int i = 0; i < o->nlower; i++)
        inode_drop(o->lower[i]);
    if (o->upper)
        inode_drop(o->upper);
    if (o->work)
        inode_drop(o->work);
    kfree(o->lower);
    kfree(o->opts);
    kfree(o);
}

int ovl_mount(const char *opts, int *ro, struct inode **root)
{
    struct ovl *o = opts ? kzalloc(sizeof *o) : 0;
    if (!o)
        return opts ? -ENOMEM : -EINVAL;
    int r = parse(o, opts, ro);
    if (r == 0 && !(o->opts = kstrdup(opts)))
        r = -ENOMEM;
    if (r == 0 && *ro && o->work) {
        inode_drop(o->work);
        o->work = 0;
    }
    struct onode *n = 0;
    if (r == 0) {
        o->dev = fs_new_dev();
        if (!(n = node_new(o, o->upper, o->lower, o->nlower)))
            r = -ENOMEM;
    }
    if (r < 0) {
        ovl_free(o);
        return r;
    }
    if (*ro && !o->work)
        n->ip->nlink = 1;
    o->next = ovls;
    ovls = o;
    *root = n->ip;
    return 0;
}

/* its last mount is gone and nothing uses it (gone 1), or something may
   still (umount -l: it stays in memory, as the other filesystems' do) */
void ovl_umount(struct inode *root, int gone)
{
    struct ovl *o = root->sb;
    for (struct onode *n = o->all; n; n = n->next)
        if (n->ip->opens || n->ip->execs || n->ip->mountpoint)
            gone = 0;
    if (!gone || o->holder)
        return;
    while (o->all) {
        struct onode *n = o->all;
        while (n->kids) {
            struct kid *k = n->kids;
            n->kids = k->next;
            kfree(k);
        }
        struct inode *ip = n->ip;
        node_end(n);
        fsn_self(ip, FSN_DELETE_SELF);
        fs_inode_free(ip);
    }
    for (struct ovl **pp = &ovls; *pp; pp = &(*pp)->next)
        if (*pp == o) {
            *pp = o->next;
            break;
        }
    ovl_free(o);
}

/* is a layer of some overlay on the filesystem sb? (it may not go then) */
int ovl_uses(const void *sb)
{
    for (struct ovl *o = ovls; o; o = o->next) {
        if ((o->upper && o->upper->sb == sb) || (o->work && o->work->sb == sb))
            return 1;
        for (int i = 0; i < o->nlower; i++)
            if (o->lower[i]->sb == sb)
                return 1;
    }
    return 0;
}

/* the same, a RAM filesystem's: they have no sb, but each its st_dev */
int ovl_uses_dev(uint32_t dev)
{
    for (struct ovl *o = ovls; o; o = o->next) {
        if ((o->upper && !o->upper->ops && o->upper->dev == dev) || (o->work && !o->work->ops && o->work->dev == dev))
            return 1;
        for (int i = 0; i < o->nlower; i++)
            if (!o->lower[i]->ops && o->lower[i]->dev == dev)
                return 1;
    }
    return 0;
}

const char *ovl_opts(const struct inode *root) { return ((const struct ovl *)root->sb)->opts; }

/* the layer statfs tells of */
struct inode *ovl_top(const struct inode *root)
{
    const struct ovl *o = root->sb;
    return o->upper ? o->upper : o->lower[0];
}
