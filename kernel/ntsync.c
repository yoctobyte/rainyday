/* Rainyday: /dev/ntsync (ticket 0085), NT's waitable objects in the
   kernel: semaphores, mutexes, events, and waits on any or all of up to
   64 of them. Linux's interface, ioctl for ioctl (Linux 6.14's
   drivers/misc/ntsync.c, Documentation/userspace-api/ntsync.rst), so Wine
   and NOT use it as they would on Linux.

   An open of /dev/ntsync is a device; its ioctls make objects, each a
   file of its own, and wait on them. An object belongs to the device it
   was made by: a wait takes only that device's.

   Locking: system calls run under the one kernel lock, so an object's
   state and its waiters' lists change only here, between sleeps; Linux's
   per-object spinlocks and its wait-all mutex have nothing to do.

   Waiters: each object keeps two lists in arrival order, those waiting for
   any object (one entry per object they name, its alert event's too) and
   those waiting for all of theirs. A change to an object first offers it
   to its wait-all waiters (each takes all of its objects at once, or
   nothing), then to its wait-any ones, first come first served. A waiter
   is satisfied once (signaled: its index; -1 still waiting), and what it
   took (a semaphore's count, a mutex, an auto event) is taken in the same
   step, so a woken waiter only reads its index. */
#include <stdint.h>
#include "ntsync.h"
#include "errno.h"
#include "fs.h"
#include "kmalloc.h"
#include "proc.h"
#include "uaccess.h"
#include "lib/string.h"

#define O_RDWR 2

#define NTSYNC_MAX_WAIT_COUNT 64
#define NTSYNC_WAIT_REALTIME 0x1

/* _IOW, _IOR, _IOWR of 'N' (Linux's asm-generic encoding) */
#define NIOC(dir, nr, size) ((uint64_t)(dir) << 30 | (uint64_t)(size) << 16 | (uint64_t)'N' << 8 | (nr))
#define NTSYNC_IOC_CREATE_SEM   NIOC(1, 0x80, 8)
#define NTSYNC_IOC_WAIT_ANY     NIOC(3, 0x82, 40)
#define NTSYNC_IOC_WAIT_ALL     NIOC(3, 0x83, 40)
#define NTSYNC_IOC_CREATE_MUTEX NIOC(1, 0x84, 8)
#define NTSYNC_IOC_CREATE_EVENT NIOC(1, 0x87, 8)
#define NTSYNC_IOC_SEM_RELEASE  NIOC(3, 0x81, 4)
#define NTSYNC_IOC_MUTEX_UNLOCK NIOC(3, 0x85, 8)
#define NTSYNC_IOC_MUTEX_KILL   NIOC(1, 0x86, 4)
#define NTSYNC_IOC_EVENT_SET    NIOC(2, 0x88, 4)
#define NTSYNC_IOC_EVENT_RESET  NIOC(2, 0x89, 4)
#define NTSYNC_IOC_EVENT_PULSE  NIOC(2, 0x8a, 4)
#define NTSYNC_IOC_SEM_READ     NIOC(2, 0x8b, 8)
#define NTSYNC_IOC_MUTEX_READ   NIOC(2, 0x8c, 8)
#define NTSYNC_IOC_EVENT_READ   NIOC(2, 0x8d, 8)

struct wait_args {                      /* struct ntsync_wait_args */
    uint64_t timeout;                   /* absolute, ns; ~0: none */
    uint64_t objs;                      /* the objects' descriptors (uint32_t each) */
    uint32_t count, index, flags, owner, alert, pad;
};

enum { SEM, MUTEX, EVENT };

struct q;
struct entry {                          /* a waiter on one object */
    struct entry *next, *prev;
    struct q *q;
    struct nobj *obj;
    uint32_t index;
};

struct elist { struct entry *head, *tail; };

struct nobj {
    int type;
    struct file *dev;                   /* the device that made it (held) */
    union {
        struct { uint32_t count, max; } sem;
        struct { uint32_t count, owner; int ownerdead; } mutex;
        struct { int manual, signaled; } event;
    } u;
    struct elist any, all;
};

struct q {
    uint32_t owner;
    int32_t signaled;                   /* -1: waiting; else the index it got */
    int all, ownerdead;
    uint32_t count;                     /* the objects (the alert's entry after them) */
    struct entry e[NTSYNC_MAX_WAIT_COUNT + 1];
};

static void elist_add(struct elist *l, struct entry *e)
{
    e->next = 0;
    e->prev = l->tail;
    if (l->tail)
        l->tail->next = e;
    else
        l->head = e;
    l->tail = e;
}

static void elist_del(struct elist *l, struct entry *e)
{
    if (e->prev)
        e->prev->next = e->next;
    else
        l->head = e->next;
    if (e->next)
        e->next->prev = e->prev;
    else
        l->tail = e->prev;
    e->next = e->prev = 0;
}

static int is_signaled(const struct nobj *o, uint32_t owner)
{
    switch (o->type) {
    case SEM:
        return o->u.sem.count != 0;
    case MUTEX:
        if (o->u.mutex.owner && o->u.mutex.owner != owner)
            return 0;
        return o->u.mutex.count < UINT32_MAX;
    default:
        return o->u.event.signaled;
    }
}

/* q takes o (signaled for it) */
static void take(struct nobj *o, struct q *q)
{
    switch (o->type) {
    case SEM:
        o->u.sem.count--;
        break;
    case MUTEX:
        if (o->u.mutex.ownerdead)
            q->ownerdead = 1;
        o->u.mutex.ownerdead = 0;
        o->u.mutex.count++;
        o->u.mutex.owner = q->owner;
        break;
    default:
        if (!o->u.event.manual)
            o->u.event.signaled = 0;
    }
}

static void satisfy(struct q *q, uint32_t index)
{
    q->signaled = (int32_t)index;
    wakeup(q);
}

/* a wait-all waiter: all of its objects at once, or none */
static void try_all(struct q *q)
{
    if (q->signaled != -1)
        return;
    for (uint32_t i = 0; i < q->count; i++)
        if (!is_signaled(q->e[i].obj, q->owner))
            return;
    for (uint32_t i = 0; i < q->count; i++)
        take(q->e[i].obj, q);
    satisfy(q, 0);
}

/* o's wait-any waiters, first come first served, while it lasts */
static void try_any(struct nobj *o)
{
    for (struct entry *e = o->any.head; e; e = e->next) {
        struct q *q = e->q;
        if (q->signaled != -1 || !is_signaled(o, q->owner))
            continue;
        take(o, q);
        satisfy(q, e->index);
    }
}

/* o changed: offered to its waiters */
static void changed_obj(struct nobj *o)
{
    for (struct entry *e = o->all.head; e; e = e->next)
        try_all(e->q);
    try_any(o);
}

/* ---- the objects' files ---- */

static struct nobj *obj_of(struct file *f, struct file *dev)
{
    if (!f || f->kind != FILE_NTSYNC_OBJ)
        return 0;
    struct nobj *o = f->priv;
    return dev && o->dev != dev ? 0 : o;
}

static long obj_ioctl(struct nobj *o, uint64_t req, unsigned long arg)
{
    uint32_t a[2], v;
    switch (req) {
    case NTSYNC_IOC_SEM_RELEASE: {
        if (get_user(v, arg))
            return -EFAULT;
        if (o->type != SEM)
            return -EINVAL;
        uint32_t prev = o->u.sem.count;
        if (v > o->u.sem.max - prev)    /* (count <= max always: no wrap) */
            return -EOVERFLOW;
        o->u.sem.count = prev + v;
        changed_obj(o);
        return put_user(prev, arg) ? -EFAULT : 0;
    }
    case NTSYNC_IOC_MUTEX_UNLOCK: {
        if (copy_from_user(a, arg, 8))
            return -EFAULT;
        if (!a[0] || o->type != MUTEX)
            return -EINVAL;
        if (o->u.mutex.owner != a[0])
            return -EPERM;
        uint32_t prev = o->u.mutex.count;
        if (!--o->u.mutex.count)
            o->u.mutex.owner = 0;
        changed_obj(o);
        return put_user(prev, arg + 4) ? -EFAULT : 0;
    }
    case NTSYNC_IOC_MUTEX_KILL:
        if (get_user(v, arg))
            return -EFAULT;
        if (!v || o->type != MUTEX)
            return -EINVAL;
        if (o->u.mutex.owner != v)
            return -EPERM;
        o->u.mutex.ownerdead = 1;
        o->u.mutex.owner = 0;
        o->u.mutex.count = 0;
        changed_obj(o);
        return 0;
    case NTSYNC_IOC_EVENT_SET:
    case NTSYNC_IOC_EVENT_PULSE:
        if (o->type != EVENT)
            return -EINVAL;
        v = (uint32_t)o->u.event.signaled;
        o->u.event.signaled = 1;
        changed_obj(o);
        if (req == NTSYNC_IOC_EVENT_PULSE)
            o->u.event.signaled = 0;
        return put_user(v, arg) ? -EFAULT : 0;
    case NTSYNC_IOC_EVENT_RESET:
        if (o->type != EVENT)
            return -EINVAL;
        v = (uint32_t)o->u.event.signaled;
        o->u.event.signaled = 0;
        return put_user(v, arg) ? -EFAULT : 0;
    case NTSYNC_IOC_SEM_READ:
        if (o->type != SEM)
            return -EINVAL;
        a[0] = o->u.sem.count, a[1] = o->u.sem.max;
        return copy_to_user(arg, a, 8) ? -EFAULT : 0;
    case NTSYNC_IOC_MUTEX_READ:
        if (o->type != MUTEX)
            return -EINVAL;
        a[0] = o->u.mutex.owner, a[1] = o->u.mutex.count;
        if (copy_to_user(arg, a, 8))
            return -EFAULT;
        return o->u.mutex.ownerdead ? -EOWNERDEAD : 0;
    case NTSYNC_IOC_EVENT_READ:
        if (o->type != EVENT)
            return -EINVAL;
        a[0] = (uint32_t)o->u.event.manual, a[1] = (uint32_t)o->u.event.signaled;
        return copy_to_user(arg, a, 8) ? -EFAULT : 0;
    }
    return -ENOTTY;
}

static long obj_new(struct file *dev, int type, unsigned long arg)
{
    uint32_t a[2];
    if (copy_from_user(a, arg, 8))
        return -EFAULT;
    if ((type == SEM && a[0] > a[1]) || (type == MUTEX && !a[0] != !a[1]))
        return -EINVAL;
    struct nobj *o = kmalloc(sizeof *o);
    if (!o)
        return -ENOMEM;
    memset(o, 0, sizeof *o);
    o->type = type;
    if (type == SEM)
        o->u.sem.count = a[0], o->u.sem.max = a[1];
    else if (type == MUTEX)
        o->u.mutex.owner = a[0], o->u.mutex.count = a[1];
    else
        o->u.event.manual = a[0] != 0, o->u.event.signaled = a[1] != 0;
    struct file *f = file_new(FILE_NTSYNC_OBJ, O_RDWR);
    if (!f) {
        kfree(o);
        return -ENOMEM;
    }
    o->dev = file_dup(dev);
    f->priv = o;
    int fd = fd_install(f, 0, 1);       /* (O_CLOEXEC, as Linux's) */
    if (fd < 0)
        file_put(f);                    /* (ntsync_close frees o) */
    return fd;
}

/* ---- waits ---- */

/* the deadline's tick: 0 none; 1 already past */
static long deadline(const struct wait_args *w, uint64_t *tick)
{
    *tick = 0;
    if (w->timeout == UINT64_MAX)
        return 0;
    int64_t s, ns;
    if (clock_read((w->flags & NTSYNC_WAIT_REALTIME) ? 0 : 1, &s, &ns) < 0)
        return -EINVAL;
    int64_t ds = (int64_t)(w->timeout / 1000000000u) - s, dns = (int64_t)(w->timeout % 1000000000u) - ns;
    if (dns < 0)
        dns += 1000000000, ds--;
    *tick = ds < 0 ? 1 : ticks_after(ds, dns);
    if (!*tick)
        *tick = 1;
    return 0;
}

static long wait(struct file *dev, unsigned long arg, int all)
{
    struct wait_args w;
    if (copy_from_user(&w, arg, sizeof w))
        return -EFAULT;
    if (w.pad || (w.flags & ~(uint32_t)NTSYNC_WAIT_REALTIME) || !w.owner || w.count > NTSYNC_MAX_WAIT_COUNT)
        return -EINVAL;
    uint32_t fds[NTSYNC_MAX_WAIT_COUNT + 1];
    if (w.count && copy_from_user(fds, w.objs, (uint64_t)w.count * 4))
        return -EFAULT;
    uint32_t total = w.count;
    if (w.alert)
        fds[total++] = w.alert;
    struct q *q = kmalloc(sizeof *q);
    if (!q)
        return -ENOMEM;
    q->owner = w.owner, q->signaled = -1, q->all = all, q->ownerdead = 0, q->count = w.count;
    for (uint32_t i = 0; i < total; i++) {      /* (fd_get: held until the call returns) */
        struct nobj *o = obj_of(fd_get((int32_t)fds[i]), dev);
        for (uint32_t j = 0; o && all && j < i && i < w.count; j++)
            if (q->e[j].obj == o)
                o = 0;                  /* (wait-all: distinct objects) */
        if (!o) {
            kfree(q);
            return -EINVAL;
        }
        q->e[i].q = q, q->e[i].obj = o, q->e[i].index = i;
    }
    uint64_t tick;
    long r = deadline(&w, &tick);
    if (r < 0) {
        kfree(q);
        return r;
    }
    for (uint32_t i = 0; i < total; i++)
        elist_add(all && i < w.count ? &q->e[i].obj->all : &q->e[i].obj->any, &q->e[i]);
    if (all)                            /* (signaled already: the objects first, then the alert) */
        try_all(q);
    for (uint32_t i = all ? w.count : 0; i < total && q->signaled == -1; i++)
        try_any(q->e[i].obj);
    r = 0;
    while (q->signaled == -1) {
        if (tick && ticks >= tick) {
            r = -ETIMEDOUT;
            break;
        }
        if (sleep_until(q, tick) < 0) {
            r = -EINTR;
            break;
        }
    }
    for (uint32_t i = 0; i < total; i++)
        elist_del(all && i < w.count ? &q->e[i].obj->all : &q->e[i].obj->any, &q->e[i]);
    if (q->signaled != -1) {            /* (got it, a signal or not: told) */
        uint32_t idx = (uint32_t)q->signaled;
        r = q->ownerdead ? -EOWNERDEAD : 0;
        if (put_user(idx, arg + 20))    /* (index: after timeout, objs, count) */
            r = -EFAULT;
    }
    kfree(q);
    return r;
}

/* ---- the device ---- */

int ntsync_open(struct file **out, int flags)
{
    struct file *f = file_new(FILE_NTSYNC, flags);
    if (!f)
        return -ENOMEM;
    *out = f;
    return 0;
}

long ntsync_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    if (f->kind == FILE_NTSYNC_OBJ)
        return obj_ioctl(f->priv, req, arg);
    switch (req) {
    case NTSYNC_IOC_CREATE_SEM:   return obj_new(f, SEM, arg);
    case NTSYNC_IOC_CREATE_MUTEX: return obj_new(f, MUTEX, arg);
    case NTSYNC_IOC_CREATE_EVENT: return obj_new(f, EVENT, arg);
    case NTSYNC_IOC_WAIT_ANY:     return wait(f, arg, 0);
    case NTSYNC_IOC_WAIT_ALL:     return wait(f, arg, 1);
    }
    return -ENOTTY;
}

/* the last reference gone (a waiter holds its objects' files: none is
   waited on here) */
void ntsync_close(struct file *f)
{
    if (f->kind != FILE_NTSYNC_OBJ || !f->priv)
        return;
    struct nobj *o = f->priv;
    f->priv = 0;
    file_put(o->dev);
    kfree(o);
}

void ntsync_make_node(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "ntsync", S_IFCHR | 0666, DEV_NTSYNC);
}
