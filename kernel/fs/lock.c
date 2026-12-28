/* Rainyday: advisory file locks, as on Linux.
   - POSIX record locks (fcntl F_GETLK/F_SETLK/F_SETLKW): byte ranges,
     owned by the process; any close of a descriptor for the file, or the
     process's exit, releases them.
   - Open file description locks (F_OFD_*) and flock(): owned by the open
     file; its last close releases them. flock locks the whole file and is
     independent of the fcntl locks.
   A lock blocks another owner's lock on an overlapping range when either
   one is a write (exclusive) lock. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../ns.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../uabi.h"
#include "../net/socket.h"

#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2

enum { POSIX, OFD, FLOCK };             /* the three families */

struct lock {
    struct inode *ip;
    int family;
    uint64_t owner;                     /* POSIX: the process id; else the struct file */
    int pid;                            /* reported by F_GETLK */
    int type;                           /* F_RDLCK or F_WRLCK */
    uint64_t start, end;                /* inclusive */
    struct lock *next;
};

static struct lock *locks;
static int lock_chan;                   /* waiters for a lock to go */

/* what a descriptor's locks are on: its inode, or a socket's own (Linux's
   sockets have an inode; systemd locks its namespace storage socket),
   made on its first lock (make) and gone with the socket */
static struct inode *lock_ip(struct file *f, int make)
{
    if (f->inode)
        return f->inode;
    if (f->kind != FILE_SOCKET || !f->sock)
        return 0;
    struct socket *so = f->sock;
    if (!so->lock_ip && make) {
        so->lock_ip = kzalloc(sizeof *so->lock_ip);
        if (so->lock_ip) {
            so->lock_ip->ino = so->id;
            so->lock_ip->mode = 0140777;            /* S_IFSOCK */
        }
    }
    return so->lock_ip;
}

/* a socket goes: its locks (none should be left: its last close took them) */
void lock_socket_gone(struct inode *ip)
{
    for (struct lock **pp = &locks; *pp;) {
        struct lock *l = *pp;
        if (l->ip == ip) {
            *pp = l->next;
            kfree(l);
        } else {
            pp = &l->next;
        }
    }
    kfree(ip);
    wakeup(&lock_chan);
}

static int same_owner(const struct lock *l, int family, uint64_t owner)
{
    /* POSIX and OFD locks are one namespace for conflicts, distinct owners */
    return l->owner == owner && (l->family == FLOCK) == (family == FLOCK);
}

/* the conflicting lock that starts first (what F_GETLK reports: Linux
   keeps a file's locks in order and gives the first; the list here is
   newest first, so the lowest start is looked for) */
static struct lock *conflict(struct inode *ip, int family, uint64_t owner, int type,
                             uint64_t start, uint64_t end)
{
    struct lock *first = 0;
    for (struct lock *l = locks; l; l = l->next) {
        if (l->ip != ip || (l->family == FLOCK) != (family == FLOCK) ||
            same_owner(l, family, owner))
            continue;
        if (l->end < start || l->start > end)
            continue;
        if ((l->type == F_WRLCK || type == F_WRLCK) && (!first || l->start < first->start))
            first = l;
    }
    return first;
}

/* drop owner's locks on [start, end], keeping the parts outside it */
static int carve(struct inode *ip, int family, uint64_t owner, uint64_t start, uint64_t end)
{
    for (struct lock **link = &locks; *link;) {
        struct lock *l = *link;
        if (l->ip != ip || !same_owner(l, family, owner) || l->end < start || l->start > end) {
            link = &l->next;
            continue;
        }
        if (l->start < start && l->end > end) {         /* split around the hole */
            struct lock *tail = kmalloc(sizeof *tail);
            if (!tail)
                return -ENOLCK;
            *tail = *l;
            tail->start = end + 1;
            l->end = start - 1;
            tail->next = l->next;
            l->next = tail;
            link = &tail->next;
        } else if (l->start < start) {
            l->end = start - 1;
            link = &l->next;
        } else if (l->end > end) {
            l->start = end + 1;
            link = &l->next;
        } else {
            *link = l->next;
            kfree(l);
        }
    }
    return 0;
}

static int set_lock(struct inode *ip, int family, uint64_t owner, int type, uint64_t start,
                    uint64_t end, int wait)
{
    if (type != F_UNLCK) {
        while (conflict(ip, family, owner, type, start, end)) {
            if (!wait)
                return family == FLOCK ? -EWOULDBLOCK : -EAGAIN;
            if (sleep_on(&lock_chan) < 0)
                return -EINTR;
        }
    }
    int r = carve(ip, family, owner, start, end);
    if (r == 0 && type != F_UNLCK) {
        struct lock *l = kmalloc(sizeof *l);
        if (!l)
            return -ENOLCK;
        l->ip = ip;
        l->family = family;
        l->owner = owner;
        l->pid = current ? current->tgid : 0;
        l->type = type;
        l->start = start;
        l->end = end;
        l->next = locks;
        locks = l;
    }
    wakeup(&lock_chan);                 /* a change may let a waiter in */
    return r;
}

/* struct flock with 64-bit offsets (where those are aligned to 4, i386's: no padding) */
struct flock_k {
    int16_t type, whence;
    int64_t start, len;
    int32_t pid;
};

struct flock32_k {                      /* a 32-bit program's old one */
    int16_t type, whence;
    int32_t start, len;
#ifdef ARCH_FLOCK_SYSID                 /* (MIPS) */
    int32_t sysid, pid, pad[4];
#else
    int32_t pid;
#endif
};

/* fcntl F_GETLK/F_SETLK/F_SETLKW and the F_OFD_ forms */
long lock_fcntl(struct file *f, int cmd, unsigned long arg)
{
    struct inode *ip = lock_ip(f, 1);
    if (!ip)
        return f->kind == FILE_SOCKET ? -ENOMEM : -EBADF;
    struct flock_k fl0, *fl = &fl0;     /* (copied in once; F_GETLK's answer copied out) */
    int small = UWORD == 4 && cmd <= 7; /* (a 32-bit program's F_GETLK64 to F_SETLKW64, 12 on, and F_OFD_: this struct) */
    if (cmd >= 12 && cmd <= 14)
        cmd -= 7;
    if (small) {
        struct flock32_k s;
        if (copy_from_user(&s, arg, sizeof s))
            return -EFAULT;
        fl0 = (struct flock_k){ s.type, s.whence, s.start, s.len, s.pid };
    } else if (copy_from_user(&fl0, arg, sizeof fl0)) {
        return -EFAULT;
    }
    int ofd = cmd >= 36;
    int family = ofd ? OFD : POSIX;
    uint64_t owner = ofd ? (uint64_t)(unsigned long)f : (uint64_t)current->tgid;
    if (ofd && fl->pid != 0)
        return -EINVAL;
    int64_t base;
    switch (fl->whence) {
    case 0: base = 0; break;
    case 1: base = (int64_t)f->off; break;
    case 2: base = (int64_t)ip->size; break;
    default: return -EINVAL;
    }
    int64_t s = base + fl->start, e;
    if (fl->len > 0) {
        e = s + fl->len - 1;
    } else if (fl->len < 0) {
        e = s - 1;
        s += fl->len;
    } else {
        e = INT64_MAX;                  /* to the end, however far it grows */
    }
    if (s < 0)
        return -EINVAL;
    uint64_t start = (uint64_t)s, end = (uint64_t)e;
    int type = fl->type;
    if (type != F_RDLCK && type != F_WRLCK && type != F_UNLCK)
        return -EINVAL;
    if (cmd == 5 || cmd == 36) {        /* F_GETLK, F_OFD_GETLK */
        struct lock *l = type == F_UNLCK ? 0 : conflict(ip, family, owner, type, start, end);
        if (!l) {
            fl->type = F_UNLCK;
        } else {
            fl->type = (int16_t)l->type;
            fl->whence = 0;
            fl->start = (int64_t)l->start;
            fl->len = l->end == INT64_MAX ? 0 : (int64_t)(l->end - l->start + 1);
            fl->pid = l->family == POSIX ? pid_vnr(l->pid) : -1;
        }
        if (small) {
            if (fl->start > 0x7FFFFFFF || fl->len > 0x7FFFFFFF)
                return -EOVERFLOW;
            struct flock32_k s = { .type = fl->type, .whence = fl->whence, .start = (int32_t)fl->start,
                                   .len = (int32_t)fl->len, .pid = fl->pid };
            return copy_to_user(arg, &s, sizeof s);
        }
        return copy_to_user(arg, &fl0, sizeof fl0);
    }
    /* a read lock needs the file open for reading, a write lock for writing */
    int acc = f->flags & 3;
    if ((type == F_RDLCK && acc == 1) || (type == F_WRLCK && acc == 0))
        return -EBADF;
    return set_lock(ip, family, owner, type, start, end, cmd == 7 || cmd == 38);
}

/* flock(fd, op): LOCK_SH 1, LOCK_EX 2, LOCK_NB 4, LOCK_UN 8 */
long lock_flock(struct file *f, int op)
{
    struct inode *ip = lock_ip(f, 1);
    if (!ip)
        return f->kind == FILE_SOCKET ? -ENOMEM : -EBADF;
    int how = op & ~4, type;
    if (how == 1)
        type = F_RDLCK;
    else if (how == 2)
        type = F_WRLCK;
    else if (how == 8)
        type = F_UNLCK;
    else
        return -EINVAL;
    /* changing a lock's kind is not atomic on Linux either: drop, then take */
    if (type != F_UNLCK)
        carve(ip, FLOCK, (uint64_t)(unsigned long)f, 0, INT64_MAX);
    return set_lock(ip, FLOCK, (uint64_t)(unsigned long)f, type, 0, INT64_MAX, !(op & 4));
}

/* a process closed a descriptor for ip: its POSIX locks on ip go */
void lock_close_fd(struct file *f)
{
    struct inode *ip = lock_ip(f, 0);
    if (ip && current && locks) {
        carve(ip, POSIX, (uint64_t)current->tgid, 0, UINT64_MAX);
        wakeup(&lock_chan);
    }
}

/* an open file's last close: its OFD and flock locks go */
void lock_close_file(struct file *f)
{
    struct inode *ip = lock_ip(f, 0);
    if (ip && locks) {
        carve(ip, OFD, (uint64_t)(unsigned long)f, 0, UINT64_MAX);
        carve(ip, FLOCK, (uint64_t)(unsigned long)f, 0, UINT64_MAX);
        wakeup(&lock_chan);
    }
}

/* /proc/locks */
int lock_describe(char *buf, size_t n)
{
    int len = 0, i = 1;
    for (struct lock *l = locks; l && len < (int)n; l = l->next, i++) {
        static const char *const fam[] = { "POSIX", "OFDLCK", "FLOCK" };
        char end[24];
        if (l->end >= (uint64_t)INT64_MAX)
            ksnprintf(end, sizeof end, "EOF");
        else
            ksnprintf(end, sizeof end, "%llu", l->end);
        len += ksnprintf(buf + len, n - (size_t)len, "%d: %s  ADVISORY  %s %d %02x:%02x:%llu %llu %s\n",
                         i, fam[l->family], l->type == F_WRLCK ? "WRITE" : "READ ",
                         l->family == OFD ? -1 : pid_vnr(l->pid), (l->ip->dev >> 8) & 0xFF,
                         l->ip->dev & 0xFF, l->ip->ino, l->start, end);
    }
    return len < (int)n ? len : (int)n - 1;
}
