/* Rainyday: inotify. An instance is a file of events; a watch ties it to an
   inode with a mask. The filesystem reports what happens through the fsn_*
   calls: to the inode (its own watches) and, with the name, to the
   directory it was found in, as Linux does. Events queue on the instance
   (identical ones in a row merge; past a limit, one IN_Q_OVERFLOW), and are
   read as struct inotify_event records whose names pad to 16 bytes.

   A watch holds its inode by pointer: inodes are not freed while named, and
   a deleted one ends its watches (IN_DELETE_SELF, IN_IGNORED) before its
   number can be reused. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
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

#define MAX_QUEUED   INOTIFY_MAX_QUEUED
#define MAX_WATCHES  INOTIFY_MAX_WATCHES

struct ievent {
    struct ievent *next;
    int32_t wd;
    uint32_t mask, cookie, len;         /* len: the name with its padding */
    char name[];
};

struct inotify {
    struct ievent *head, *tail;
    int queued;
    uint64_t bytes;                     /* for FIONREAD */
    int next_wd;
};

struct iwatch {
    struct iwatch *next;                /* all watches, of every instance */
    struct inotify *in;
    struct inode *ip;
    int32_t wd;
    uint32_t mask;
};

static struct iwatch *watches;
static int nwatches;
static uint32_t cookies;

static void queue(struct inotify *in, int32_t wd, uint32_t mask, uint32_t cookie,
                  const char *name, size_t nlen)
{
    uint32_t len = nlen ? (uint32_t)((nlen + 1 + 15) & ~(size_t)15) : 0;
    struct ievent *t = in->tail;
    if (t && t->wd == wd && t->mask == mask && t->cookie == cookie &&
        (t->len ? nlen && strlen(t->name) == nlen && memcmp(t->name, name, nlen) == 0 : !nlen))
        return;                         /* the same as the last: merged */
    if (in->queued >= MAX_QUEUED) {
        if (in->queued > MAX_QUEUED)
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
    for (struct iwatch **pp = &watches; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            nwatches--;
            break;
        }
    kfree(w);
}

/* an event for the watches on ip; name: the child it is about */
static void report(struct inode *ip, uint32_t mask, uint32_t cookie, const char *name, size_t nlen)
{
    for (struct iwatch *w = watches, *nx; w; w = nx) {
        nx = w->next;
        if (w->ip != ip || !(w->mask & mask & IN_ALL_EVENTS))
            continue;
        queue(w->in, w->wd, mask, cookie, name, nlen);
        if (w->mask & IN_ONESHOT) {
            queue(w->in, w->wd, IN_IGNORED, 0, 0, 0);
            unwatch(w);
        }
    }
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

/* something happened to ip itself: to it, and to its directory by name */
void fsn_inode(struct inode *ip, uint32_t mask)
{
    if (ip && !ip->ops) {               /* the times (RAM inodes; see fsn_child) */
        if (mask & FSN_MODIFY)
            fs_stamp(ip, FS_MTIME | FS_CTIME);
        else if (mask & FSN_ATTRIB)
            fs_stamp(ip, FS_CTIME);
        else if (mask & FSN_ACCESS)
            fs_atime(ip);
    } else if (ip && (mask & FSN_ACCESS) && ip->ops->accessed) {
        ip->ops->accessed(ip);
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
    if (!dir->ops)                      /* ramfs: the entry that names it */
        for (struct dentry *d = dir->children; d; d = d->next)
            if (d->inode == ip) {
                name = d->name;
                break;
            }
    if (!name)
        name = ip->dname;
    if (name)
        report(dir, mask, 0, name, strlen(name));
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
    for (struct iwatch *w = watches, *nx; w; w = nx) {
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
    struct inotify *in = kzalloc(sizeof *in);
    if (!in)
        return -ENOMEM;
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
    for (struct iwatch *w = watches; w; w = w->next)
        if (w->in == in && w->ip == ip) {
            if (mask & IN_MASK_CREATE)
                return -EEXIST;
            w->mask = (mask & IN_MASK_ADD) ? w->mask | keep : keep;
            return w->wd;
        }
    if (nwatches >= MAX_WATCHES)
        return -ENOSPC;
    struct iwatch *w = kzalloc(sizeof *w);
    if (!w)
        return -ENOMEM;
    w->in = in;
    w->ip = ip;
    w->wd = in->next_wd++;
    w->mask = keep;
    w->next = watches;
    watches = w;
    nwatches++;
    return w->wd;
}

long sys_inotify_rm_watch(int fd, int wd)
{
    long err;
    struct inotify *in = instance(fd, &err);
    if (!in)
        return err;
    for (struct iwatch *w = watches; w; w = w->next)
        if (w->in == in && w->wd == wd) {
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

void inotify_close(struct file *f)
{
    struct inotify *in = f->priv;
    for (struct iwatch *w = watches, *nx; w; w = nx) {
        nx = w->next;
        if (w->in == in)
            unwatch(w);
    }
    for (struct ievent *e = in->head, *nx; e; e = nx) {
        nx = e->next;
        kfree(e);
    }
}
