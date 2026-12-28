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
#include "../cred.h"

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

/* F_SETLKW's waiters, POSIX ones: who waits for whom (Linux's
   blocked_hash), for the deadlock check */
#define WAITERS 64
static struct { uint64_t owner, blocker; } waiting[WAITERS];

static uint64_t blocker_of(uint64_t owner)
{
    for (int i = 0; i < WAITERS; i++)
        if (waiting[i].owner == owner)
            return waiting[i].blocker;
    return 0;
}

/* would owner waiting for blocker close a circle: blocker waits, through
   others, for owner (Linux's posix_locks_deadlock: EDEADLK, at most
   10 steps looked through) */
static int would_deadlock(uint64_t owner, uint64_t blocker)
{
    for (int i = 0; i < 10 && blocker; i++) {
        if (blocker == owner)
            return 1;
        blocker = blocker_of(blocker);
    }
    return 0;
}

static int set_lock(struct inode *ip, int family, uint64_t owner, int type, uint64_t start,
                    uint64_t end, int wait)
{
    if (type != F_UNLCK) {
        struct lock *c;
        while ((c = conflict(ip, family, owner, type, start, end))) {
            if (!wait)
                return family == FLOCK ? -EWOULDBLOCK : -EAGAIN;
            int slot = -1;
            if (family == POSIX && c->family == POSIX) {
                if (would_deadlock(owner, c->owner))
                    return -EDEADLK;
                for (int i = 0; i < WAITERS && slot < 0; i++)
                    if (!waiting[i].owner)
                        slot = i;
                if (slot >= 0)          /* (all taken: waits unchecked, as before) */
                    waiting[slot].owner = owner, waiting[slot].blocker = c->owner;
            }
            int r = sleep_on(&lock_chan);
            if (slot >= 0)
                waiting[slot].owner = waiting[slot].blocker = 0;
            if (r < 0)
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

/* ---- leases (F_SETLEASE): a holder told, by SIGIO or F_SETSIG's signal,
   that another opens the file (a read lease: for writing; a write lease:
   at all) or truncates it; the opener waits until the holder lets go or
   lease-break-time (45 s) passes, then the lease goes (or becomes a read
   lease, for a reader). Linux's fs/locks.c, without its delegations. */

static int lease_secs = 45;             /* /proc/sys/fs/lease-break-time */

struct lease {
    struct file *f;
    struct inode *ip;
    int type;                           /* F_RDLCK or F_WRLCK */
    int target;                         /* while broken: F_RDLCK or F_UNLCK; else -1 */
    uint64_t deadline;                  /* the tick it goes by force */
    struct lease *next;
};
static struct lease *leases;
static int lease_chan;

/* openers asleep in lease_break: they count as opens (and writers) of the
   file, as Linux's, whose opener has the file open already */
#define LEASE_WAITERS 32
static struct { struct inode *ip; int write; } lease_waiting[LEASE_WAITERS];

static void lease_waiters(struct inode *ip, int *opens, int *writers)
{
    for (int i = 0; i < LEASE_WAITERS; i++)
        if (lease_waiting[i].ip == ip) {
            (*opens)++;
            if (lease_waiting[i].write)
                (*writers)++;
        }
}

static struct lease *lease_of(struct file *f)
{
    for (struct lease *l = leases; l; l = l->next)
        if (l->f == f)
            return l;
    return 0;
}

static void lease_drop(struct lease *g)
{
    for (struct lease **pp = &leases; *pp; pp = &(*pp)->next)
        if (*pp == g) {
            *pp = g->next;
            g->f->leased = 0;
            kfree(g);
            break;
        }
    wakeup(&lease_chan);
}

long lease_get(struct file *f)
{
    struct lease *l = lease_of(f);
    return !l ? F_UNLCK : l->target >= 0 ? l->target : l->type;
}

long lease_set(struct file *f, long type)
{
    if (type != F_RDLCK && type != F_WRLCK && type != F_UNLCK)
        return -EINVAL;
    struct inode *ip = f->inode;
    if (f->kind != FILE_INODE || !ip || (ip->mode & S_IFMT) != S_IFREG)
        return -EINVAL;
    if (current->fsuid != ip->uid && !capable(CAP_LEASE))
        return -EACCES;
    struct lease *mine = lease_of(f);
    if (type == F_UNLCK) {
        if (!mine)
            return -EAGAIN;             /* (none to take away: Linux's generic_delete_lease) */
        lease_drop(mine);
        return 0;
    }
    /* the other opens: a write lease wants none, a read lease no writer
       (Linux's check_conflicting_open; this file's own write counts, and
       the openers waiting for a break) */
    int writers = ip->writers, opens = ip->opens;
    lease_waiters(ip, &opens, &writers);
    if (type == F_WRLCK ? opens > 1 : writers > 0)
        return -EAGAIN;
    for (struct lease *l = leases; l; l = l->next)
        if (l != mine && l->ip == ip && (type == F_WRLCK || l->type == F_WRLCK || l->target == F_UNLCK))
            return -EAGAIN;
    if (!mine) {
        mine = kmalloc(sizeof *mine);
        if (!mine)
            return -ENOMEM;
        memset(mine, 0, sizeof *mine);
        mine->f = f;
        mine->ip = ip;
        mine->target = -1;
        mine->next = leases;
        leases = mine;
        f->leased = 1;
    }
    mine->type = (int)type;
    if (type == F_RDLCK)
        mine->target = -1;              /* (a read lease and no writer: what a break wanted) */
    if (!f->owner)
        f->owner = current->tgid;       /* (told by its signal: the setter, as Linux's) */
    wakeup(&lease_chan);
    return 0;
}

/* an open of ip (write: for writing, or a truncate) by another file: the
   leases in its way broken and waited out; -EWOULDBLOCK (nonblock: the
   break begun) or -EINTR */
long lease_break(struct inode *ip, int write, int nonblock)
{
    if (!leases)
        return 0;
    for (;;) {
        struct lease *in_way = 0;
        for (struct lease *l = leases; l; l = l->next) {
            if (l->ip != ip || (!write && l->type == F_RDLCK && l->target != F_UNLCK))
                continue;
            if (l->target < 0 || (write && l->target == F_RDLCK)) {     /* begin (or widen) its break */
                l->target = write ? F_UNLCK : F_RDLCK;
                l->deadline = ticks + (uint64_t)lease_secs * HZ;
                int o = l->f->owner, sig = l->f->sigio ? l->f->sigio : SIGIO;
                struct proc *p = o > 0 ? proc_find(o) : 0;
                if (p)
                    signal_send_process(p, sig);
                else if (o < 0)
                    signal_send_group(-o, sig);
            }
            if ((int64_t)(ticks - l->deadline) >= 0) {   /* waited out: taken away (or made a read lease) */
                if (l->target == F_RDLCK) {
                    l->type = F_RDLCK;
                    l->target = -1;
                } else
                    lease_drop(l);
                in_way = (struct lease *)1;     /* (the list changed: look again) */
                break;
            }
            if (!in_way || (int64_t)(l->deadline - in_way->deadline) < 0)
                in_way = l;
        }
        if (!in_way)
            return 0;
        if (in_way == (struct lease *)1)
            continue;
        if (nonblock)
            return -EWOULDBLOCK;
        inode_hold(ip);                 /* (not freed while the caller sleeps on it) */
        int slot = -1;
        for (int i = 0; i < LEASE_WAITERS && slot < 0; i++)
            if (!lease_waiting[i].ip)
                slot = i;
        if (slot >= 0)
            lease_waiting[slot].ip = ip, lease_waiting[slot].write = write;
        int r = sleep_until(&lease_chan, in_way->deadline);
        if (slot >= 0)
            lease_waiting[slot].ip = 0;
        inode_drop(ip);
        if (r < 0)
            return -EINTR;
    }
}

/* a file's last close: its lease goes */
void lease_close_file(struct file *f)
{
    struct lease *l = f->leased ? lease_of(f) : 0;
    if (l)
        lease_drop(l);
}

/* /proc/sys/fs/lease-break-time: set (secs >= 0) or read (-1) */
int lease_break_time(int secs)
{
    if (secs >= 0 && secs < 1000000)
        lease_secs = secs;
    return lease_secs;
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
