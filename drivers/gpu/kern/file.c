/* drivers/gpu/kern: FreeBSD's file layer and devfs, as much as LinuxKPI's
   character devices need, and the entry the host side's bridge takes to
   them (bsd_dev_*, kern.h).

   devfs: make_dev and its aliases put a name (DRM's "dri/card0", an alias
   of LinuxKPI's cdev for the minor) in a table here. Opening it makes a
   struct file and calls the cdev's d_fdopen, as devfs does; LinuxKPI's
   takes the file over (finit: its linuxfileops) and answers ENXIO, devfs's
   "the file is yours". From then on the file's ops are called: ioctl (the
   argument already copied in by the bridge, as FreeBSD's kernel copies it),
   read (into the client's memory, through copyout), poll, close.

   Files the kernel side makes for itself (dma-buf and sync_file fds:
   falloc, finstall) get numbers in a table of their own; the bridge
   turns them into the client's descriptors. Except inside a client's
   ioctl, where a descriptor is the client's, as in Linux's kernel: a
   number given out (get_unused_fd_flags: the driver may write it into
   the client's memory at once) is one the client's kernel keeps free
   for the file; fd_install fills it as the ioctl ends (the bridge's
   hooks turn the file into the kernel's kind: a sync_file into a fence
   of the kernel's); a number looked up (an in-fence's) is the client's
   descriptor, taken over and made a file here. select and poll wakeups
   (selwakeup) call the bridge's hook, which polls its files again. No
   kqueue (knotes), no vnodes (a cdev's file has a stand-in naming the
   device, bsd_dev_open's). */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/malloc.h>
#include <sys/conf.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>
#include <sys/filio.h>
#include <sys/event.h>
#include <sys/selinfo.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/poll.h>
#include <sys/stdarg.h>
#include "../host/hc.h"
#include "kern.h"

static struct mtx devmtx;               /* the name table, the fd table (zeroed: usable) */

void dev_lock(void) { mtx_lock(&devmtx); }
void dev_unlock(void) { mtx_unlock(&devmtx); }

/* ---- devfs: names ---- */

struct dname {
    char name[SPECNAMELEN + 1];
    struct cdev *dev;                   /* the device (an alias: its parent's) */
    struct cdev *self;                  /* the cdev made for this name */
    struct dname *next;
};
static struct dname *names;
static int next_unit = 1;

static struct cdev *cdev_new(struct cdevsw *sw, int unit, void *drv1, void *drv2)
{
    struct cdev *d = hc_malloc(sizeof *d);
    if (!d)
        return NULL;
    memset(d, 0, sizeof *d);
    d->si_devsw = sw;
    d->si_drv0 = unit;
    d->si_drv1 = drv1;
    d->si_drv2 = drv2;
    d->si_refcount = 1;
    return d;
}

/* the name taken (0), or EEXIST, or ENOMEM */
static int name_add(struct cdev *self, struct cdev *dev, const char *fmt, va_list ap)
{
    struct dname *n = hc_malloc(sizeof *n);
    if (!n)
        return ENOMEM;
    vsnprintf(n->name, sizeof n->name, fmt, ap);
    strlcpy(self->si_name, n->name, sizeof self->si_name);
    self->si_flags |= SI_NAMED;
    n->dev = dev;
    n->self = self;
    dev_lock();
    for (struct dname *o = names; o; o = o->next)
        if (strcmp(o->name, n->name) == 0) {
            dev_unlock();
            hc_free(n);
            return EEXIST;
        }
    n->next = names;
    names = n;
    dev_unlock();
    return 0;
}

void make_dev_args_init_impl(struct make_dev_args *args, size_t sz)
{
    memset(args, 0, sz);
    args->mda_size = sz;
}

static int make_va(struct make_dev_args *a, struct cdev **cdev, const char *fmt, va_list ap)
{
    struct cdev *d = cdev_new(a->mda_devsw, a->mda_unit, a->mda_si_drv1, a->mda_si_drv2);
    if (!d)
        return ENOMEM;
    int e = name_add(d, d, fmt, ap);
    if (e) {
        hc_free(d);
        return e;
    }
    atomic_add_int(&next_unit, 1);
    /* on its cdevsw's list, as FreeBSD's make_dev puts it (LinuxKPI's
       linux_find_cdev walks it) */
    if (d->si_devsw) {
        dev_lock();
        LIST_INSERT_HEAD(&d->si_devsw->d_devs, d, si_list);
        dev_unlock();
    }
    *cdev = d;
    return 0;
}

int make_dev_s(struct make_dev_args *args, struct cdev **cdev, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int e = make_va(args, cdev, fmt, ap);
    va_end(ap);
    return e;
}

struct cdev *make_dev(struct cdevsw *devsw, int unit, uid_t uid, gid_t gid, int perms, const char *fmt, ...)
{
    struct make_dev_args a;
    struct cdev *d = NULL;
    va_list ap;
    (void)uid; (void)gid; (void)perms;
    make_dev_args_init(&a);
    a.mda_devsw = devsw;
    a.mda_unit = unit;
    va_start(ap, fmt);
    int e = make_va(&a, &d, fmt, ap);
    va_end(ap);
    if (e)
        panic("make_dev: %d", e);
    return d;
}

struct cdev *make_dev_credf(int flags, struct cdevsw *devsw, int unit, struct ucred *cr, uid_t uid, gid_t gid,
                            int mode, const char *fmt, ...)
{
    struct make_dev_args a;
    struct cdev *d = NULL;
    va_list ap;
    (void)cr; (void)uid; (void)gid; (void)mode;
    make_dev_args_init(&a);
    a.mda_devsw = devsw;
    a.mda_unit = unit;
    va_start(ap, fmt);
    int e = make_va(&a, &d, fmt, ap);
    va_end(ap);
    if (e && !(flags & MAKEDEV_CHECKNAME))
        panic("make_dev_credf: %d", e);
    return e ? NULL : d;
}

int make_dev_alias_p(int flags, struct cdev **cdev, struct cdev *pdev, const char *fmt, ...)
{
    (void)flags;
    struct cdev *d = cdev_new(pdev->si_devsw, pdev->si_drv0, pdev->si_drv1, pdev->si_drv2);
    if (!d)
        return ENOMEM;
    d->si_flags = SI_ALIAS | SI_NAMED;
    d->si_parent = pdev;
    va_list ap;
    va_start(ap, fmt);
    int e = name_add(d, pdev, fmt, ap);
    va_end(ap);
    if (e) {
        hc_free(d);
        return e;
    }
    *cdev = d;
    return 0;
}

void destroy_dev(struct cdev *dev)
{
    dev_lock();
    for (struct dname **pp = &names; *pp;)
        if ((*pp)->self == dev || (*pp)->dev == dev) {
            struct dname *n = *pp;
            *pp = n->next;
            if (n->self != dev)
                n->self->si_flags &= ~SI_NAMED; /* (an alias of it: its cdev stays, unnamed) */
            hc_free(n);
        } else
            pp = &(*pp)->next;
    if (dev->si_list.le_prev) {
        LIST_REMOVE(dev, si_list);
        dev->si_list.le_prev = NULL;
    }
    dev_unlock();
    dev->si_flags &= ~SI_NAMED;
    /* (the struct cdev stays: open files may still name it) */
}

const char *devtoname(struct cdev *cdev) { return cdev->si_name; }
dev_t dev2udev(struct cdev *x) { return x ? (dev_t)(uintptr_t)x : NODEV; }

/* the names, for the bridge (DRIHOST_DEVICE): fn(name) for each with the
   prefix */
void bsd_dev_names(const char *prefix, void (*fn)(void *arg, const char *name), void *arg)
{
    size_t n = strlen(prefix);
    dev_lock();
    for (struct dname *d = names; d; d = d->next)
        if (strncmp(d->name, prefix, n) == 0)
            fn(arg, d->name);
    dev_unlock();
}

/* ---- files ---- */

static int bad_rdwr(struct file *fp, struct uio *uio, struct ucred *cred, int flags, struct thread *td)
{
    (void)fp; (void)uio; (void)cred; (void)flags; (void)td;
    return EBADF;
}
static int bad_close(struct file *fp, struct thread *td) { (void)fp; (void)td; return 0; }
static const struct fileops badops = { .fo_read = bad_rdwr, .fo_write = bad_rdwr, .fo_close = bad_close };

static struct ucred cred0;

static struct file *file_new(void)
{
    struct file *fp = hc_malloc(sizeof *fp);
    if (!fp)
        return NULL;
    memset(fp, 0, sizeof *fp);
    fp->f_count = 1;
    fp->f_ops = &badops;
    fp->f_cred = &cred0;
    return fp;
}

void finit(struct file *fp, u_int flag, short type, void *data, const struct fileops *ops)
{
    fp->f_data = data;
    fp->f_flag = flag;
    fp->f_type = type;
    atomic_store_rel_ptr((volatile uintptr_t *)&fp->f_ops, (uintptr_t)ops);
}

int _fdrop(struct file *fp, struct thread *td)
{
    int e = 0;
    if (fp->f_ops != &badops)
        e = fo_close(fp, td);
    hc_free(fp->f_vnode);               /* (a cdev's, bsd_dev_open's: the file's own) */
    hc_free(fp);
    return e;
}

/* the kernel side's own descriptors */
#define NFD 256
static struct file *fds[NFD];

/* a client's ioctl: the numbers of its given out, not yet filled */
#define NPEND 8
struct bsd_call {
    void *uctx;
    int n;
    struct { int fd; struct file *fp; } pend[NPEND];
};
static struct bsd_fdhooks fdhooks;

void bsd_set_fdhooks(const struct bsd_fdhooks *h) { fdhooks = *h; }

/* the call this thread serves, with the hooks to reach the client (0:
   descriptors are the table's here); while a hook runs, none */
static struct bsd_call *call_of(void)
{
    return fdhooks.reserve ? bsd_tdx(curthread)->call : NULL;
}

int _falloc_noinstall(struct thread *td, struct file **resultfp, u_int n)
{
    (void)td;
    struct file *fp = file_new();
    if (!fp)
        return ENFILE;
    fp->f_count = n;
    *resultfp = fp;
    return 0;
}

int finstall(struct thread *td, struct file *fp, int *resultfd, int flags, struct filecaps *fcaps)
{
    (void)td; (void)fcaps;
    struct bsd_call *c = call_of();
    if (c) {
        if (c->n == NPEND)
            return EMFILE;
        struct bsd_tdx *x = bsd_tdx(curthread);
        x->call = NULL;
        int n = fdhooks.reserve(c->uctx, (flags & O_CLOEXEC) != 0);
        x->call = c;
        if (n < 0)
            return EMFILE;
        fhold(fp);
        c->pend[c->n].fd = n;
        c->pend[c->n++].fp = fp;
        *resultfd = n;
        return 0;
    }
    dev_lock();
    for (int i = 0; i < NFD; i++)
        if (!fds[i]) {
            fhold(fp);
            fds[i] = fp;
            dev_unlock();
            *resultfd = i;
            return 0;
        }
    dev_unlock();
    return EMFILE;
}

int falloc_caps(struct thread *td, struct file **resultfp, int *resultfd, int flags, struct filecaps *fcaps)
{
    struct file *fp;
    int e = _falloc_noinstall(td, &fp, 1);
    if (e)
        return e;
    if (resultfd) {
        e = finstall(td, fp, resultfd, flags, fcaps);
        if (e) {
            fdrop(fp, td);
            return e;
        }
    }
    if (resultfp)
        *resultfp = fp;
    else
        fdrop(fp, td);
    return 0;
}

static int fd_get(int fd, struct file **fpp)
{
    struct bsd_call *c = call_of();
    if (c) {
        for (int i = 0; i < c->n; i++)
            if (c->pend[i].fd == fd) {
                fhold(c->pend[i].fp);
                *fpp = c->pend[i].fp;
                return 0;
            }
        struct bsd_tdx *x = bsd_tdx(curthread);
        x->call = NULL;
        struct file *fp = fd >= 0 ? fdhooks.take(c->uctx, fd) : NULL;
        x->call = c;
        if (!fp)
            return EBADF;
        *fpp = fp;
        return 0;
    }
    if (fd < 0 || fd >= NFD)
        return EBADF;
    dev_lock();
    struct file *fp = fds[fd];
    if (fp)
        fhold(fp);
    dev_unlock();
    if (!fp)
        return EBADF;
    *fpp = fp;
    return 0;
}

int fget(struct thread *td, int fd, const cap_rights_t *rightsp, struct file **fpp)
{
    (void)td; (void)rightsp;
    return fd_get(fd, fpp);
}

int fget_unlocked(struct thread *td, int fd, const cap_rights_t *needrightsp, struct file **fpp)
{
    (void)td; (void)needrightsp;
    return fd_get(fd, fpp);
}

void fdclose(struct thread *td, struct file *fp, int idx)
{
    struct bsd_call *c = call_of();
    if (c) {                            /* (put_unused_fd: a number given back) */
        for (int i = 0; i < c->n; i++)
            if (c->pend[i].fd == idx && c->pend[i].fp == fp) {
                c->pend[i] = c->pend[--c->n];
                struct bsd_tdx *x = bsd_tdx(td);
                x->call = NULL;
                fdhooks.unreserve(c->uctx, idx);
                x->call = c;
                fdrop(fp, td);
                return;
            }
        return;
    }
    dev_lock();
    int mine = idx >= 0 && idx < NFD && fds[idx] == fp;
    if (mine)
        fds[idx] = NULL;
    dev_unlock();
    if (mine)
        fdrop(fp, td);
}

/* the bridge's: a kernel-side descriptor's file, taken out of the table
   (the caller holds the table's reference now) */
struct file *bsd_fd_take(int fd)
{
    struct file *fp = NULL;
    if (fd < 0 || fd >= NFD)
        return NULL;
    dev_lock();
    fp = fds[fd];
    fds[fd] = NULL;
    dev_unlock();
    return fp;
}

/* the ops a file does not have */
int invfo_rdwr(struct file *fp, struct uio *uio, struct ucred *cred, int flags, struct thread *td)
{
    (void)fp; (void)uio; (void)cred; (void)flags; (void)td;
    return EOPNOTSUPP;
}
int invfo_truncate(struct file *fp, off_t length, struct ucred *cred, struct thread *td)
{
    (void)fp; (void)length; (void)cred; (void)td;
    return EINVAL;
}
int invfo_kqfilter(struct file *fp, struct knote *kn) { (void)fp; (void)kn; return EINVAL; }
int invfo_chmod(struct file *fp, mode_t mode, struct ucred *cred, struct thread *td)
{
    (void)fp; (void)mode; (void)cred; (void)td;
    return EINVAL;
}
int invfo_chown(struct file *fp, uid_t uid, gid_t gid, struct ucred *cred, struct thread *td)
{
    (void)fp; (void)uid; (void)gid; (void)cred; (void)td;
    return EINVAL;
}
int invfo_sendfile(struct file *fp, int sockfd, struct uio *hdr_uio, struct uio *trl_uio, off_t offset,
                   size_t nbytes, off_t *sent, int flags, struct thread *td)
{
    (void)fp; (void)sockfd; (void)hdr_uio; (void)trl_uio; (void)offset; (void)nbytes; (void)sent; (void)flags;
    (void)td;
    return EINVAL;
}

/* SIGIO owners: no signals here */
pid_t fgetown(struct sigio **sigiop) { (void)sigiop; return 0; }
int fsetown(pid_t pgid, struct sigio **sigiop) { (void)pgid; (void)sigiop; return 0; }
void funsetown(struct sigio **sigiop) { (void)sigiop; }

void *fiodgname_buf_get_ptr(void *fgnp, u_long com)
{
    (void)com;
    return ((struct fiodgname_arg *)fgnp)->buf;
}

/* ---- select, poll, kqueue ---- */

static void (*selhook)(void);

void bsd_set_selhook(void (*fn)(void)) { selhook = fn; }

void selrecord(struct thread *selector, struct selinfo *sip) { (void)selector; (void)sip; }
void selwakeup(struct selinfo *sip)
{
    (void)sip;
    if (selhook)
        selhook();
}
void seldrain(struct selinfo *sip) { selwakeup(sip); }

void knlist_init(struct knlist *knl, void *lock, void (*kl_lock)(void *), void (*kl_unlock)(void *),
                 void (*kl_assert_lock)(void *, int))
{
    memset(knl, 0, sizeof *knl);
    knl->kl_lockarg = lock;
    knl->kl_lock = kl_lock;
    knl->kl_unlock = kl_unlock;
    knl->kl_assert_lock = kl_assert_lock;
}
void knlist_add(struct knlist *knl, struct knote *kn, int islocked) { (void)knl; (void)kn; (void)islocked; }
void knlist_remove(struct knlist *knl, struct knote *kn, int islocked) { (void)knl; (void)kn; (void)islocked; }
void knote(struct knlist *list, long hint, int lockflags) { (void)list; (void)hint; (void)lockflags; }
int knote_triv_copy(struct knote *kn, struct proc *p1) { (void)kn; (void)p1; return 0; }

/* ---- vnodes: none ---- */

void vref(struct vnode *vp) { (void)vp; }
void vrele(struct vnode *vp) { (void)vp; }
int _vn_lock(struct vnode *vp, int flags, const char *file, int line)
{
    (void)vp; (void)flags; (void)file; (void)line;
    return ENOENT;
}
int vn_open(struct nameidata *ndp, int *flagp, int cmode, struct file *fp)
{
    (void)ndp; (void)flagp; (void)cmode; (void)fp;
    return ENOENT;                      /* (firmware from files: not here yet) */
}
int vn_close(struct vnode *vp, int flags, struct ucred *file_cred, struct thread *td)
{
    (void)vp; (void)flags; (void)file_cred; (void)td;
    return 0;
}
int vn_rdwr(enum uio_rw rw, struct vnode *vp, void *base, int len, off_t offset, enum uio_seg segflg, int ioflg,
            struct ucred *active_cred, struct ucred *file_cred, ssize_t *aresid, struct thread *td)
{
    (void)rw; (void)vp; (void)base; (void)len; (void)offset; (void)segflg; (void)ioflg; (void)active_cred;
    (void)file_cred; (void)aresid; (void)td;
    return EIO;
}
int vn_fill_kinfo_vnode(struct vnode *vp, struct kinfo_file *kif) { (void)vp; (void)kif; return 0; }

/* ---- the bridge's entry: a client's open file ---- */

static void set_uaccess(int (*fn)(void *, void *, void *, size_t, int), void *ctx)
{
    struct bsd_tdx *x = bsd_tdx(curthread);
    x->uaccess = fn;
    x->uctx = ctx;
}

/* the device named, opened (fflags: FREAD, FWRITE, O_NONBLOCK as
   FreeBSD's); 0 and *fpp, or an errno (FreeBSD's) */
int bsd_dev_open(const char *name, int fflags, struct file **fpp, int (*ua)(void *, void *, void *, size_t, int),
                 void *uctx)
{
    struct cdev *dev = NULL;
    dev_lock();
    for (struct dname *d = names; d; d = d->next)
        if (strcmp(d->name, name) == 0) {
            dev = d->dev;
            break;
        }
    dev_unlock();
    if (!dev || !(dev->si_flags & SI_NAMED))
        return ENXIO;
    struct cdevsw *sw = dev->si_devsw;
    if (!sw || !sw->d_fdopen)
        return ENODEV;                  /* (only LinuxKPI's kind of cdev) */
    struct file *fp = file_new();
    if (!fp)
        return ENFILE;
    fp->f_flag = fflags;
    /* the vnode devfs would give the file: what names the device (DRM
       finds its minor through v_rdev); nothing else of a vnode here */
    struct vnode *vp = hc_malloc(sizeof *vp);
    if (!vp) {
        hc_free(fp);
        return ENOMEM;
    }
    memset(vp, 0, sizeof *vp);
    vp->v_type = VCHR;
    vp->v_rdev = dev;
    fp->f_vnode = vp;
    set_uaccess(ua, uctx);
    int e = sw->d_fdopen(dev, fflags, curthread, fp);
    set_uaccess(NULL, NULL);
    if (e == ENXIO && fp->f_ops != &badops)
        e = 0;                          /* taken over: devfs's way */
    else if (e == 0)
        e = ENODEV;
    if (e) {
        hc_free(fp->f_vnode);
        hc_free(fp);
        return e;
    }
    *fpp = fp;
    return 0;
}

int bsd_file_ioctl(struct file *fp, unsigned long cmd, void *data, int (*ua)(void *, void *, void *, size_t, int),
                   void *uctx)
{
    struct thread *td = curthread;
    struct bsd_call call = { .uctx = uctx };
    set_uaccess(ua, uctx);
    bsd_tdx(td)->call = &call;
    td->td_fpop = fp;
    int e = fo_ioctl(fp, cmd, data, fp->f_cred, td);
    td->td_fpop = NULL;
    bsd_tdx(td)->call = NULL;
    /* the numbers given out: filled (fd_install made the file LinuxKPI's),
       or not (the bridge frees them) */
    for (int i = 0; i < call.n; i++) {
        if (fdhooks.fill)
            fdhooks.fill(uctx, call.pend[i].fd, call.pend[i].fp->f_ops != &badops ? call.pend[i].fp : NULL);
        fdrop(call.pend[i].fp, td);
    }
    set_uaccess(NULL, NULL);
    return e;
}

/* len bytes into the client's buf (at uaddr); *got the count */
int bsd_file_read(struct file *fp, void *uaddr, size_t len, size_t *got,
                  int (*ua)(void *, void *, void *, size_t, int), void *uctx)
{
    struct thread *td = curthread;
    struct iovec iov = { .iov_base = uaddr, .iov_len = len };
    struct uio uio = { .uio_iov = &iov, .uio_iovcnt = 1, .uio_offset = 0, .uio_resid = (ssize_t)len,
                       .uio_segflg = UIO_USERSPACE, .uio_rw = UIO_READ, .uio_td = td };
    set_uaccess(ua, uctx);
    td->td_fpop = fp;
    int e = fo_read(fp, &uio, fp->f_cred, 0, td);
    td->td_fpop = NULL;
    set_uaccess(NULL, NULL);
    *got = len - (size_t)uio.uio_resid;
    return e;
}

/* the poll events ready now (POLLIN and the like, FreeBSD's = Linux's) */
int bsd_file_poll(struct file *fp, int events)
{
    struct thread *td = curthread;
    td->td_fpop = fp;
    int r = fo_poll(fp, events, fp->f_cred, td);
    td->td_fpop = NULL;
    return r;
}

/* another reference to fp (the bridge keeps one: an object passed to a client) */
void bsd_file_hold(struct file *fp)
{
    fhold(fp);
}

void bsd_file_close(struct file *fp)
{
    fdrop(fp, curthread);
}

/* the file's f_data (LinuxKPI's linux_file, for drm/bridge.c, which
   cannot name FreeBSD's struct file) */
void *bsd_file_data(struct file *fp) { return fp->f_data; }
