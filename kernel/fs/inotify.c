/* Rainyday: inotify. An instance is a file of events; a watch ties it to an
   inode with a mask. The filesystem reports what happens through the fsn_*
   calls: to the inode (its own watches) and, with the name, to the
   directory it was found in, as Linux does. Events queue on the instance
   (identical ones in a row merge; past a limit, one IN_Q_OVERFLOW), and are
   read as struct inotify_event records whose names pad to 16 bytes.

   Instances and watches are counted by user, the one that made the
   instance, as Linux: /proc/sys/fs/inotify says how many of each. Watches
   are found by inode through a hash that grows with them, so an event costs
   the watches on its own inode and not everyone's.

   A watch holds its inode by pointer: inodes are not freed while named, and
   a deleted one ends its watches (IN_DELETE_SELF, IN_IGNORED) before its
   number can be reused. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../mm.h"
#include "../lib/string.h"

#define IN_ACCESS        0x00000001
#define IN_MODIFY        0x00000002
#define IN_ATTRIB        0x00000004
#define IN_CLOSE_WRITE   0x00000008
#define IN_CLOSE_NOWRITE 0x00000010
#define IN_OPEN          0x00000020
#define IN_MOVED_FROM    0x00000040
#define IN_MOVED_TO      0x00000080
#define IN_CREATE        0x00000100
#define IN_DELETE        0x00000200
#define IN_DELETE_SELF   0x00000400
#define IN_MOVE_SELF     0x00000800
#define IN_ALL_EVENTS    0x00000FFF
#define IN_Q_OVERFLOW    0x00004000
#define IN_IGNORED       0x00008000
#define IN_ONLYDIR       0x01000000
#define IN_DONT_FOLLOW   0x02000000
#define IN_EXCL_UNLINK   0x04000000
#define IN_MASK_CREATE   0x10000000
#define IN_MASK_ADD      0x20000000
#define IN_ISDIR         0x40000000
#define IN_ONESHOT       0x80000000

#define O_NONBLOCK 04000
#define O_CLOEXEC  02000000

/* the limits, set in /proc/sys/fs/inotify (fs/procfs.c): Linux's defaults,
   the watches one to 16 KiB of memory (inotify_defaults) */
int inotify_max[3] = { [INOTIFY_WATCHES] = 8192, [INOTIFY_INSTANCES] = 128, [INOTIFY_QUEUED] = 16384 };

/* what a user has; made with their first instance, freed with the last */
struct iuser {
    struct iuser *next;
    uint32_t uid;
    int instances, watches;
};
static struct iuser *iusers;

struct ievent {
    struct ievent *next;
    int32_t wd;
    uint32_t mask, cookie, len;         /* len: the name with its padding */
    char name[];
};

struct inotify {
    struct ievent *head, *tail;
    int queued, max_queued;             /* (the limit when it was made) */
    uint64_t bytes;                     /* for FIONREAD */
    int next_wd;
    struct iuser *user;
    struct iwatch *mine;                /* its watches, by inext */
};

struct iwatch {
    struct iwatch *next, **pprev;       /* in the hash, by inode */
    struct iwatch *inext, **ipprev;     /* the instance's */
    struct inotify *in;
    struct inode *ip;
    int32_t wd;
    uint32_t mask;
};

static struct iwatch **hash;            /* nhash chains, a power of two; made with the first watch */
static uint32_t nhash;
static int nwatches;
static uint32_t cookies;

static uint32_t slot(const struct inode *ip, uint32_t n)
{
    uint32_t h = (uint32_t)((uintptr_t)ip >> 4) * 0x9E3779B1u;
    return (h ^ h >> 16) & (n - 1);
}

/* the watches that may be on ip (others share the chain); 0: none */
static struct iwatch *chain(const struct inode *ip)
{
    return nhash ? hash[slot(ip, nhash)] : 0;
}

static void link_watch(struct iwatch *w)
{
    struct iwatch **h = &hash[slot(w->ip, nhash)];
    w->next = *h;
    w->pprev = h;
    if (w->next)
        w->next->pprev = &w->next;
    *h = w;
}

/* a hash twice as large when the chains hold more than one watch each on
   average; without the memory for it the old one goes on. -1: none at all */
static int hash_room(void)
{
    if ((uint32_t)nwatches < nhash)
        return 0;
    uint32_t n = nhash ? nhash * 2 : 32, old = nhash;
    struct iwatch **t = kzalloc(n * sizeof *t), **was = hash;
    if (!t)
        return nhash ? 0 : -1;
    hash = t;
    nhash = n;
    for (uint32_t i = 0; i < old; i++)
        for (struct iwatch *w = was[i], *nx; w; w = nx) {
            nx = w->next;
            link_watch(w);
        }
    kfree(was);
    return 0;
}

static void queue(struct inotify *in, int32_t wd, uint32_t mask, uint32_t cookie,
                  const char *name, size_t nlen)
{
    uint32_t len = nlen ? (uint32_t)((nlen + 1 + 15) & ~(size_t)15) : 0;
    struct ievent *t = in->tail;
    if (t && t->wd == wd && t->mask == mask && t->cookie == cookie &&
        (t->len ? nlen && strlen(t->name) == nlen && memcmp(t->name, name, nlen) == 0 : !nlen))
        return;                         /* the same as the last: merged */
    if (in->queued >= in->max_queued) {
        if (in->queued > in->max_queued)
            return;                     /* the overflow is queued already */
        wd = -1;
        mask = IN_Q_OVERFLOW;
        cookie = 0;
        len = 0;
        nlen = 0;
    }
    struct ievent *e = kzalloc(sizeof *e + len);
    if (!e)
        return;
    e->wd = wd;
    e->mask = mask;
    e->cookie = cookie;
    e->len = len;
    if (nlen)
        memcpy(e->name, name, nlen);
    if (in->tail)
        in->tail->next = e;
    else
        in->head = e;
    in->tail = e;
    in->queued++;
    in->bytes += 16 + len;
    wakeup(&poll_chan);
}

static void unwatch(struct iwatch *w)
{
    *w->pprev = w->next;
    if (w->next)
        w->next->pprev = w->pprev;
    *w->ipprev = w->inext;
    if (w->inext)
        w->inext->ipprev = w->ipprev;
    nwatches--;
    w->in->user->watches--;
    kfree(w);
}

/* an event for the watches on ip; name: the child it is about (gone: that
   child is no longer in ip, which IN_EXCL_UNLINK watches are not told of) */
static void report_as(struct inode *ip, uint32_t mask, uint32_t cookie, const char *name, size_t nlen, int gone)
{
    for (struct iwatch *w = chain(ip), *nx; w; w = nx) {
        nx = w->next;
        if (w->ip != ip || !(w->mask & mask & IN_ALL_EVENTS) || (gone && (w->mask & IN_EXCL_UNLINK)))
            continue;
        queue(w->in, w->wd, mask, cookie, name, nlen);
        if (w->mask & IN_ONESHOT) {
            queue(w->in, w->wd, IN_IGNORED, 0, 0, 0);
            unwatch(w);
        }
    }
}

static void report(struct inode *ip, uint32_t mask, uint32_t cookie, const char *name, size_t nlen)
{
    report_as(ip, mask, cookie, name, nlen, 0);
}

static uint32_t isdir(struct inode *ip)
{
    return ip && (ip->mode & S_IFMT) == S_IFDIR ? IN_ISDIR : 0;
}

/* something happened to the entry name in dir: create, delete, a move */
void fsn_child(struct inode *dir, uint32_t mask, const char *name, size_t len, struct inode *child,
               uint32_t cookie)
{
    /* the times (RAM inodes: a disk's or FUSE's filesystem keeps its own):
       an entry made, gone or moved changes the directory; a moved one's
       own ctime too, as Linux */
    if (dir && !dir->ops && (mask & (FSN_CREATE | FSN_DELETE | FSN_MOVED_FROM | FSN_MOVED_TO)))
        fs_stamp(dir, FS_MTIME | FS_CTIME);
    if (child && !child->ops && (mask & FSN_MOVED_TO))
        fs_stamp(child, FS_CTIME);
    if (nwatches)
        report(dir, mask | isdir(child), cookie, name, len);
}

/* f was read: its access time by how its mount was made and it was opened
   (noatime, O_NOATIME: it stays), then the watchers */
void fsn_read(struct file *f)
{
    struct inode *ip = f->inode;
    int fl = f->mnt ? mount_flags(f->mnt) : MNT_RELATIME, dir = isdir(ip) != 0;
    if (!(f->flags & 01000000) && !(fl & MNT_NOATIME) && !(dir && (fl & MNT_NODIRATIME))) {
        if (!ip->ops)
            fs_atime(ip, !(fl & MNT_RELATIME));
        else if (ip->ops->accessed)
            ip->ops->accessed(ip, !(fl & MNT_RELATIME));
    }
    fsn_inode(ip, FSN_ACCESS);
}

/* something happened to ip itself: to it, and to its directory by name */
void fsn_inode(struct inode *ip, uint32_t mask)
{
    if (ip && !ip->ops) {               /* the times (RAM inodes; see fsn_child) */
        if (mask & FSN_MODIFY)
            fs_stamp(ip, FS_MTIME | FS_CTIME);
        else if (mask & FSN_ATTRIB)
            fs_stamp(ip, FS_CTIME);
    }
    if (!nwatches || !ip)
        return;
    mask |= isdir(ip);
    struct inode *dir = ip->dparent;    /* the directory first, as Linux */
    if (!dir || dir == ip) {
        report(ip, mask, 0, 0, 0);
        return;
    }
    const char *name = 0;
    int gone = ip->nlink == 0 && (ip->mode & S_IFMT) != S_IFDIR;     /* (unlinked, still open) */
    if (!dir->ops) {                    /* ramfs: the entry that names it */
        for (struct dentry *d = dir->children; d; d = d->next)
            if (d->inode == ip) {
                name = d->name;
                break;
            }
        gone |= !name;                  /* (its links all elsewhere now) */
    }
    if (!name)
        name = ip->dname;
    if (name)
        report_as(dir, mask, 0, name, strlen(name), gone);
    report(ip, mask, 0, 0, 0);
}

/* to ip's own watches only: MOVE_SELF, ATTRIB for a changed link count,
   or DELETE_SELF, after which its watches end */
void fsn_self(struct inode *ip, uint32_t mask)
{
    if (ip && !ip->ops && (mask & FSN_ATTRIB))
        fs_stamp(ip, FS_CTIME);         /* (its link count changed) */
    if (!nwatches || !ip)
        return;
    report(ip, mask, 0, 0, 0);
    if (mask != IN_DELETE_SELF)
        return;
    for (struct iwatch *w = chain(ip), *nx; w; w = nx) {
        nx = w->next;
        if (w->ip == ip) {
            queue(w->in, w->wd, IN_IGNORED, 0, 0, 0);
            unwatch(w);
        }
    }
}

uint32_t fsn_cookie(void)
{
    return ++cookies ? cookies : ++cookies;
}

/* a file closes, last time: what it was opened for */
void fsn_close(struct file *f)
{
    if (f->inode)
        fsn_inode(f->inode, (f->flags & 3) ? IN_CLOSE_WRITE : IN_CLOSE_NOWRITE);
}

/* ---- the instance ---- */

long sys_inotify_init1(int flags)
{
    if (flags & ~(O_NONBLOCK | O_CLOEXEC))
        return -EINVAL;
    uint32_t uid = current->euid;
    struct iuser *u = iusers;
    while (u && u->uid != uid)
        u = u->next;
    if ((u ? u->instances : 0) >= inotify_max[INOTIFY_INSTANCES])
        return -EMFILE;
    struct inotify *in = kzalloc(sizeof *in);
    if (!in)
        return -ENOMEM;
    if (!u) {
        u = kzalloc(sizeof *u);
        if (!u) {
            kfree(in);
            return -ENOMEM;
        }
        u->uid = uid;
        u->next = iusers;
        iusers = u;
    }
    u->instances++;
    in->user = u;
    in->max_queued = inotify_max[INOTIFY_QUEUED];
    in->next_wd = 1;
    return event_install(FILE_INOTIFY, in, flags);
}

static struct inotify *instance(int fd, long *err)
{
    struct file *f = fd_get(fd);
    *err = !f ? -EBADF : f->kind != FILE_INOTIFY ? -EINVAL : 0;
    return *err ? 0 : f->priv;
}

/* the path is looked up and may be read: the caller checked */
long inotify_add(int fd, struct inode *ip, uint32_t mask)
{
    long err;
    struct inotify *in = instance(fd, &err);
    if (!in)
        return err;
    if (!(mask & IN_ALL_EVENTS) || ((mask & IN_MASK_ADD) && (mask & IN_MASK_CREATE)))
        return -EINVAL;
    if ((mask & IN_ONLYDIR) && (ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    uint32_t keep = mask & (IN_ALL_EVENTS | IN_ONESHOT | IN_EXCL_UNLINK);
    for (struct iwatch *w = chain(ip); w; w = w->next)
        if (w->in == in && w->ip == ip) {
            if (mask & IN_MASK_CREATE)
                return -EEXIST;
            w->mask = (mask & IN_MASK_ADD) ? w->mask | keep : keep;
            return w->wd;
        }
    if (in->user->watches >= inotify_max[INOTIFY_WATCHES])
        return -ENOSPC;
    struct iwatch *w = hash_room() == 0 ? kzalloc(sizeof *w) : 0;
    if (!w)
        return -ENOMEM;
    w->in = in;
    w->ip = ip;
    w->wd = in->next_wd++;
    w->mask = keep;
    link_watch(w);
    w->inext = in->mine;
    w->ipprev = &in->mine;
    if (w->inext)
        w->inext->ipprev = &w->inext;
    in->mine = w;
    nwatches++;
    in->user->watches++;
    return w->wd;
}

long sys_inotify_rm_watch(int fd, int wd)
{
    long err;
    struct inotify *in = instance(fd, &err);
    if (!in)
        return err;
    for (struct iwatch *w = in->mine; w; w = w->inext)
        if (w->wd == wd) {
            queue(in, wd, IN_IGNORED, 0, 0, 0);
            unwatch(w);
            return 0;
        }
    return -EINVAL;
}

int inotify_poll(struct file *f)
{
    return ((struct inotify *)f->priv)->head ? POLLIN : 0;
}

long inotify_bytes(struct file *f)
{
    return (long)((struct inotify *)f->priv)->bytes;
}

/* whole events, as many as fit; at least one or EINVAL */
long inotify_read(struct file *f, void *buf, uint64_t n)
{
    struct inotify *in = f->priv;
    while (!in->head) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
    }
    if (n < 16 + in->head->len)
        return -EINVAL;
    uint8_t *b = buf;
    uint64_t got = 0;
    struct ievent *e;
    while ((e = in->head) && got + 16 + e->len <= n) {
        /* off the queue before the copy: a write to the user may sleep,
           and another reader take the queue's head meanwhile (ticket 0023) */
        in->head = e->next;
        if (!in->head)
            in->tail = 0;
        in->queued--;
        in->bytes -= 16 + e->len;
        int32_t hdr[4] = { e->wd, (int32_t)e->mask, (int32_t)e->cookie, (int32_t)e->len };
        memcpy(b + got, hdr, 16);
        memcpy(b + got + 16, e->name, e->len);
        got += 16 + e->len;
        kfree(e);
    }
    return (long)got;
}

/* a device number as Linux keeps it inside: major << 20 | minor */
static uint32_t sdev(uint32_t dev)
{
    dev = dev ? dev : 1;                /* (as stat's) */
    return (dev >> 8 & 0xFFF) << 20 | (dev & 0xFF) | (dev >> 12 & 0xFFF00);
}

/* /proc/PID/fdinfo: a line a watch, as Linux's (its file handle, which
   Linux adds where the filesystem has one, is left out) */
long inotify_fdinfo(struct file *f, char *buf, size_t n)
{
    struct inotify *in = f->priv;
    size_t len = 0;
    for (struct iwatch *w = in->mine; w && n - len > 96; w = w->inext)
        len += (size_t)ksnprintf(buf + len, n - len, "inotify wd:%x ino:%llx sdev:%x mask:%x ignored_mask:0 \n",
                                 (unsigned)w->wd, (unsigned long long)w->ip->ino, sdev(w->ip->dev), w->mask);
    return (long)len;
}

/* what an instance holds, and its place in its user's count */
void inotify_drop(void *priv)
{
    struct inotify *in = priv;
    while (in->mine)
        unwatch(in->mine);
    for (struct ievent *e = in->head, *nx; e; e = nx) {
        nx = e->next;
        kfree(e);
    }
    struct iuser *u = in->user;
    if (--u->instances > 0)
        return;
    for (struct iuser **pp = &iusers; *pp; pp = &(*pp)->next)
        if (*pp == u) {
            *pp = u->next;
            break;
        }
    kfree(u);
}

/* at boot: a watch for each 16 KiB of memory, 8192 to 1048576 */
void inotify_defaults(void)
{
    uint64_t n = frames_total() / 4;
    inotify_max[INOTIFY_WATCHES] = n < 8192 ? 8192 : n > 1048576 ? 1048576 : (int)n;
}
