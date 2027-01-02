/* Rainyday: POSIX message queues. Each queue is a file in the mqueue
   filesystem (mounted where one likes, /dev/mqueue by custom), whose
   contents read as Linux's status line; mq_open gives a descriptor on it.
   Messages wait by priority, highest first, in order within one.
   mq_notify: a signal (or nothing) when a message arrives in an empty
   queue that no one is waiting on; or, for SIGEV_THREAD, the C library's
   32-byte cookie written to a netlink socket of its own (sigev_signo),
   its last byte 1 (NOTIFY_WOKENUP), or 2 (NOTIFY_REMOVED) when the
   registration goes, as Linux: the library's thread reads it and runs
   the function. */
#include <stdint.h>
#include "proc.h"
#include "cred.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "panic.h"
#include "lib/string.h"
#include "ns.h"
#include "uaccess.h"
#include "uabi.h"
#include "ownabi.h"
#include "net/socket.h"

#define O_RDONLY   0
#define O_WRONLY   1
#define O_CREAT    0100
#define O_EXCL     0200
#define O_NONBLOCK 04000
#define O_CLOEXEC  02000000

/* /proc/sys/fs/mqueue (root sets them, in Linux's ranges): what an
   unprivileged caller may ask (msg_max, msgsize_max), how many queues
   (queues_max), and a queue's size when none is asked (the defaults,
   never past the max). One set for the system, not per IPC namespace */
static int mq_lim[5] = { 10, 8192, 256, 10, 8192 };
#define MSG_MAX       mq_lim[0]
#define MSGSIZE_MAX   mq_lim[1]
#define QUEUES_MAX_V  mq_lim[2]
#define DFLT_MSG      (mq_lim[3] < mq_lim[0] ? mq_lim[3] : mq_lim[0])
#define DFLT_MSGSIZE  (mq_lim[4] < mq_lim[1] ? mq_lim[4] : mq_lim[1])
#define HARD_MSG      65536             /* and anyone */
#define HARD_MSGSIZE  (16 * 1024 * 1024)
#define MQ_PRIO_MAX   32768
#define NAME_MAX      255

#define SIGEV_SIGNAL 0
#define SIGEV_NONE   1
#define SIGEV_THREAD 2
#ifndef SI_MESGQ
#define SI_MESGQ     (-3)
#endif

struct mqmsg {
    struct mqmsg *next;
    uint32_t prio;
    uint64_t len;
    char data[];
};

struct mqueue {
    int64_t maxmsg, msgsize, curmsgs;
    uint64_t bytes;                     /* QSIZE: the bytes of the messages */
    struct mqmsg *head;                 /* highest priority first */
    int receivers;                      /* blocked in receive */
    int notify_tgid;                    /* 0: nobody */
    int notify_how, notify_sig;
    uint64_t notify_value;
    struct file *notify_file;           /* SIGEV_THREAD: the netlink socket (held) */
    uint8_t cookie[32];                 /* and what goes to it */
    int *count;                         /* its namespace's count of queues */
    struct mqueue *all_next;            /* every queue (all_queues) */
};

static void unnotify(struct mqueue *q, int how);

/* every queue, named or not yet gone: a namespace that ends redirects the
   count of those that outlive it (open, or unlinked and open) */
static struct mqueue *all_queues;
static int orphans;

struct mq_attr_k {
    int64_t flags, maxmsg, msgsize, curmsgs, pad[4];
};

/* the program's: eight longs */
static long attr_in(struct mq_attr_k *a, unsigned long u)
{
    uint8_t b[8 * UWORD];
    if (copy_from_user(b, u, sizeof b))
        return -EFAULT;
    a->flags = arg_long(get_word(b));
    a->maxmsg = arg_long(get_word(b + UWORD));
    a->msgsize = arg_long(get_word(b + 2 * UWORD));
    a->curmsgs = arg_long(get_word(b + 3 * UWORD));
    return 0;
}

static long attr_out(unsigned long u, const struct mq_attr_k *a)
{
    uint8_t b[8 * UWORD];
    memset(b, 0, sizeof b);
    put_word(b, (uint64_t)a->flags);
    put_word(b + UWORD, (uint64_t)a->maxmsg);
    put_word(b + 2 * UWORD, (uint64_t)a->msgsize);
    put_word(b + 3 * UWORD, (uint64_t)a->curmsgs);
    return copy_to_user(u, b, sizeof b);
}

/* each IPC namespace has its own queues: the first one's are here */
static struct inode *first_root;
static int first_queues;

/* the current process's IPC namespace's directory of queues, and count */
static struct inode *root(void)
{
    struct inode *r = ns_of(current, NS_IPC)->ipc.mqroot;
    return r ? r : first_root;
}

static int *queue_count(void)
{
    struct ns *ns = ns_of(current, NS_IPC);
    return ns->ipc.mqroot ? &ns->ipc.mqueues : &first_queues;
}

/* an IPC namespace ends: queues that outlive it (still open) stop counting
   in it; their q->count pointed into the freed namespace (ticket 0023) */
void mqueue_count_gone(int *count)
{
    for (struct mqueue *q = all_queues; q; q = q->all_next)
        if (q->count == count)
            q->count = &orphans;
}

/* what mounting mqueue shows */
struct inode *mqueue_root(void)
{
    return root();
}

static long status(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);
static void gone(struct inode *ip);

void mqueue_init(void)
{
    first_root = mqueue_new_root();
    if (!first_root)
        panic("mqueue: out of memory");
}

/* a new IPC namespace's (empty) directory of queues */
struct inode *mqueue_new_root(void)
{
    struct inode *r = fs_instance();
    if (r)
        r->mode = S_IFDIR | 01777;
    return r;
}

/* an IPC namespace ends: its queues are unlinked (each goes with its last
   descriptor). Still mounted somewhere, they all stay. */
void mqueue_root_free(struct inode *r)
{
    if (!r || mount_shows(r))
        return;
    cred_kernel(1);
    while (r->children)
        if (fs_unlink(fs_ipath(r), r->children->name) < 0)
            break;
    cred_kernel(0);
    if (!r->children) {
        r->nlink = 0;
        inode_reclaim(r);               /* (after the last open queue, whose directory it is) */
    }
}

/* ---- the files ---- */

static struct mqueue *mq_of(struct inode *ip)
{
    return ip && ip->rw == status ? ip->priv : 0;
}

static long status(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    if (write)
        return -EINVAL;
    struct mqueue *q = ip->priv;
    char line[128];
    int len = ksnprintf(line, sizeof line, "QSIZE:%-10llu NOTIFY:%-5d SIGNO:%-5d NOTIFY_PID:%-6d\n",
                        q->bytes, q->notify_tgid ? q->notify_how : 0,
                        q->notify_tgid && q->notify_how == SIGEV_SIGNAL ? q->notify_sig : 0,
                        q->notify_tgid);
    if (off >= (uint64_t)len)
        return 0;
    if (n > (uint64_t)len - off)
        n = (uint64_t)len - off;
    memcpy(buf, line + off, n);
    return (long)n;
}

/* the last name and the last descriptor gone: the queue goes */
static void gone(struct inode *ip)
{
    struct mqueue *q = ip->priv;
    if (!q)
        return;
    for (struct mqmsg *m = q->head, *nx; m; m = nx) {
        nx = m->next;
        kfree(m);
    }
    unnotify(q, 0);
    (*q->count)--;
    for (struct mqueue **pp = &all_queues; *pp; pp = &(*pp)->all_next)
        if (*pp == q) {
            *pp = q->all_next;
            break;
        }
    kfree(q);
    ip->priv = 0;
    ip->rw = 0;
    ip->gone = 0;
}

/* "name" as the kernel gets it (glibc drops the leading slash) */
static int name_ok(unsigned long uname, char *out)
{
    long n = strncpy_from_user(out, uname, NAME_MAX + 1);
    if (n == -EFAULT)
        return n;
    for (long i = 0; i < (n < 0 ? NAME_MAX + 1 : n); i++)
        if (out[i] == '/')
            return -EACCES;
    if (n < 0)
        return n;                       /* (-ENAMETOOLONG) */
    if (n == 0)
        return -ENOENT;
    if ((n == 1 && out[0] == '.') || (n == 2 && out[0] == '.' && out[1] == '.'))
        return -EINVAL;
    return 0;
}

long sys_mq_open(uint64_t uname, int oflag, uint32_t mode, unsigned long uattr)
{
    struct proc *p = current;
    char name[NAME_MAX + 2];
    int r = name_ok(uname, name);
    if (r < 0)
        return r;
    struct mq_attr_k a = { 0, DFLT_MSG, DFLT_MSGSIZE, 0, { 0 } };
    if (uattr && attr_in(&a, uattr))     /* (in first, as Linux) */
        return -EFAULT;
    struct inode *ip;
    int acc = oflag & 3, made = 0;
    if (acc == 3)
        return -EINVAL;
    struct inode *dir = root();
    if (fs_lookup(fs_ipath(dir), name, &ip) == 0) {
        if ((oflag & O_CREAT) && (oflag & O_EXCL))
            return -EEXIST;
        if (!mq_of(ip))
            return -EINVAL;
        int want = acc == O_RDONLY ? 4 : acc == O_WRONLY ? 2 : 6;
        if ((r = may(ip, want)) < 0)
            return r;
    } else {
        if (!(oflag & O_CREAT))
            return -ENOENT;
        if (uattr) {
            if (a.maxmsg <= 0 || a.msgsize <= 0)
                return -EINVAL;
            int big = a.maxmsg > MSG_MAX || a.msgsize > MSGSIZE_MAX;
            if (a.maxmsg > HARD_MSG || a.msgsize > HARD_MSGSIZE || (big && !capable(CAP_SYS_RESOURCE)))
                return -EINVAL;
        }
        if (*queue_count() >= QUEUES_MAX_V && !capable(CAP_SYS_RESOURCE))
            return -ENOSPC;
        if ((r = may(dir, 3)) < 0)
            return r;
        struct mqueue *q = kzalloc(sizeof *q);
        if (!q)
            return -ENOMEM;
        q->maxmsg = a.maxmsg;
        q->msgsize = a.msgsize;
        if (fs_create(fs_ipath(dir), name, S_IFREG | (mode & 0777 & ~p->umask), &ip) < 0) {
            kfree(q);
            return -ENOMEM;
        }
        cred_new_inode(dir, ip);
        ip->priv = q;
        ip->rw = status;
        ip->gone = gone;
        q->count = queue_count();
        (*q->count)++;
        q->all_next = all_queues;
        all_queues = q;
        made = 1;
    }
    struct file *f = kzalloc(sizeof *f);
    if (!f) {
        if (made)                       /* (no queue left that its maker does not know of) */
            fs_unlink(fs_ipath(dir), name);
        return -ENOMEM;
    }
    f->kind = FILE_MQUEUE;
    f->refs = 1;
    f->flags = acc | (oflag & O_NONBLOCK);
    f->inode = ip;
    inode_hold(ip);
    int fd = fd_install(f, 0, oflag & O_CLOEXEC);
    if (fd < 0) {
        if (made)
            fs_unlink(fs_ipath(dir), name);
        file_close(f);
    }
    return fd;
}

long sys_mq_unlink(uint64_t uname)
{
    char name[NAME_MAX + 2];
    int r = name_ok(uname, name);
    if (r < 0)
        return r;
    return fs_unlink(fs_ipath(root()), name);
}

/* ---- sending and receiving ---- */

static struct mqueue *mq_file(int fd, struct file **out)
{
    struct file *f = fd_get(fd);
    if (!f || f->kind != FILE_MQUEUE)
        return 0;
    *out = f;
    return mq_of(f->inode);
}

/* an absolute CLOCK_REALTIME timeout: 0 none, else its tick; -EINVAL */
static long deadline_of(unsigned long uts, uint64_t *deadline)
{
    *deadline = 0;
    if (!uts)
        return 0;
    int64_t t[2];
    if (copy_from_user(t, uts, sizeof t))
        return -EFAULT;
    if (t[0] < 0 || t[1] < 0 || t[1] >= 1000000000)
        return -EINVAL;
    *deadline = realtime_deadline(t[0], t[1]);
    return 0;
}

/* wait on the queue's channel: 0, -EAGAIN, -ETIMEDOUT or -EINTR */
static long wait(struct file *f, uint64_t deadline, int has_timeout)
{
    if (f->flags & O_NONBLOCK)
        return -EAGAIN;
    if (has_timeout && deadline_passed(deadline))
        return -ETIMEDOUT;
    if (sleep_until(&poll_chan, has_timeout ? deadline : 0) < 0)
        return -EINTR;
    return 0;
}

/* the registration gone: a SIGEV_THREAD's socket told (how: 2
   NOTIFY_REMOVED, 1 NOTIFY_WOKENUP, 0 nothing) and let go */
static void unnotify(struct mqueue *q, int how)
{
    struct file *f = q->notify_file;
    q->notify_tgid = 0;
    q->notify_file = 0;
    if (!f)
        return;
    if (how && f->sock) {
        struct dgram meta;
        memset(&meta, 0, sizeof meta);  /* (from the kernel: port 0) */
        q->cookie[31] = (uint8_t)how;
        dgram_deliver(f->sock, &meta, q->cookie, sizeof q->cookie);
    }
    file_put(f);
}

static void notify(struct mqueue *q)
{
    if (!q->notify_tgid || q->receivers)
        return;
    if (q->notify_how == SIGEV_THREAD) {
        unnotify(q, 1);                 /* (once) */
        return;
    }
    struct proc *t = proc_find(q->notify_tgid);
    if (t && t->state != P_UNUSED && t->state != P_ZOMBIE && q->notify_how == SIGEV_SIGNAL) {
        struct ksiginfo k = { SI_MESGQ, current->tgid, (int32_t)current->uid, 0, q->notify_value, 0,
                              0, 0, 0 };
        signal_send_process_info(proc_leader(t), q->notify_sig, &k);
    }
    q->notify_tgid = 0;                 /* once */
}

long sys_mq_timedsend(int fd, unsigned long ubuf, uint64_t len, uint32_t prio, uint64_t uts)
{
    struct file *f;
    struct mqueue *q = mq_file(fd, &f);
    if (!q || (f->flags & 3) == O_RDONLY)
        return -EBADF;
    if (prio >= MQ_PRIO_MAX)
        return -EINVAL;
    if ((int64_t)len > q->msgsize)
        return -EMSGSIZE;
    struct mqmsg *m = kmalloc(sizeof *m + len);     /* the message in first */
    if (!m)
        return -ENOMEM;
    m->prio = prio;
    m->len = len;
    if (copy_from_user(m->data, ubuf, len)) {
        kfree(m);
        return -EFAULT;
    }
    uint64_t deadline;
    long r = deadline_of(uts, &deadline);
    while (r == 0 && q->curmsgs >= q->maxmsg)
        r = wait(f, deadline, uts != 0);
    if (r < 0) {
        kfree(m);
        return r;
    }
    struct mqmsg **at = &q->head;
    while (*at && (*at)->prio >= prio)
        at = &(*at)->next;
    m->next = *at;
    *at = m;
    if (q->curmsgs++ == 0)
        notify(q);
    q->bytes += len;
    wakeup(&poll_chan);
    return 0;
}

long sys_mq_timedreceive(int fd, unsigned long ubuf, uint64_t len, unsigned long uprio, uint64_t uts)
{
    struct file *f;
    struct mqueue *q = mq_file(fd, &f);
    if (!q || (f->flags & 3) == O_WRONLY)
        return -EBADF;
    if ((int64_t)len < q->msgsize)
        return -EMSGSIZE;
    if (uprio && !uvm_range_ok(current, uprio, 4))
        return -EFAULT;
    uint64_t deadline;
    long r = deadline_of(uts, &deadline);
    if (r < 0)
        return r;
    while (!q->curmsgs) {
        q->receivers++;
        r = wait(f, deadline, uts != 0);
        q->receivers--;
        if (r < 0)
            return r;
    }
    /* checked before it leaves the queue: a bad buffer loses no message
       (unless it is unmapped meanwhile; then it is lost, as Linux's) */
    struct mqmsg *m = q->head;
    if (m->len && !uvm_range_ok(current, ubuf, m->len))
        return -EFAULT;
    q->head = m->next;
    q->curmsgs--;
    q->bytes -= m->len;
    wakeup(&poll_chan);
    long n = (long)m->len;
    uint32_t prio = m->prio;
    r = copy_to_user(ubuf, m->data, m->len);
    kfree(m);
    if (!r && uprio)
        r = put_user(prio, uprio);
    return r ? r : n;
}

long sys_mq_notify(int fd, unsigned long usev)
{
    /* struct sigevent: sigval (a word), signo, notify; in first, as Linux */
    uint8_t sev[64];
    if (usev && copy_from_user(sev, usev, sizeof sev))
        return -EFAULT;
    uint64_t value = 0;
    int32_t signo = 0, how = 0;
    if (usev) {                         /* (checked before the descriptor, as Linux) */
        value = get_word(sev);
        memcpy(&signo, sev + UWORD, 4);
        memcpy(&how, sev + UWORD + 4, 4);
        if (how != SIGEV_SIGNAL && how != SIGEV_NONE && how != SIGEV_THREAD)
            return -EINVAL;
        if (how == SIGEV_SIGNAL && (signo < 1 || signo > NSIG))
            return -EINVAL;
    }
    uint8_t cookie[32];
    struct file *sf = 0;
    if (usev && how == SIGEV_THREAD) {  /* (the cookie, then the socket, as Linux) */
        if (copy_from_user(cookie, value, sizeof cookie))
            return -EFAULT;
        sf = fd_get(signo);
        if (!sf)
            return -EBADF;
        if (sf->kind != FILE_SOCKET || !sf->sock || sf->sock->domain != AF_NETLINK)
            return -ENOTSOCK;
    }
    struct file *f;
    struct mqueue *q = mq_file(fd, &f);
    if (!q)
        return -EBADF;
    int me = current->tgid;
    if (!usev) {
        if (q->notify_tgid == me)
            unnotify(q, 2);
        return 0;
    }
    if (q->notify_tgid) {
        struct proc *t = proc_find(q->notify_tgid);
        if (t && t->state != P_UNUSED && t->state != P_ZOMBIE)
            return -EBUSY;
        unnotify(q, 2);                 /* (a dead process's) */
    }
    if (sf) {
        sf->refs++;                     /* (held while registered: a close leaves the socket) */
        q->notify_file = sf;
        memcpy(q->cookie, cookie, sizeof cookie);
    }
    q->notify_tgid = me;
    q->notify_how = how;
    q->notify_sig = signo;
    q->notify_value = value;
    return 0;
}

long sys_mq_getsetattr(int fd, unsigned long unew, unsigned long uold)
{
    struct mq_attr_k a = { 0 };         /* (read only with unew: attr_in filled it; gcc cannot tell) */
    if (unew && attr_in(&a, unew))     /* (in first, as Linux) */
        return -EFAULT;
    struct file *f;
    struct mqueue *q = mq_file(fd, &f);
    if (!q)
        return -EBADF;
    if (unew && (oflags_in((uint32_t)a.flags) & ~(uint32_t)O_NONBLOCK))
        return -EINVAL;
    if (uold) {                         /* (out before the change: a bad buffer changes nothing) */
        struct mq_attr_k o = { oflags_out(f->flags & O_NONBLOCK), q->maxmsg, q->msgsize, q->curmsgs, { 0 } };
        if (attr_out(uold, &o))
            return -EFAULT;
    }
    if (unew)
        f->flags = (f->flags & ~O_NONBLOCK) | (int)(oflags_in((uint32_t)a.flags) & O_NONBLOCK);
    return 0;
}

/* ---- the descriptor, as event.c dispatches it ---- */

int mqueue_poll(struct file *f)
{
    struct mqueue *q = mq_of(f->inode);
    if (!q)
        return 0;
    return (q->curmsgs ? POLLIN | 0x40 : 0) | (q->curmsgs < q->maxmsg ? POLLOUT | 0x100 : 0);
}

long mqueue_read(struct file *f, void *buf, uint64_t n)
{
    long r = status(f->inode, f->off, buf, n, 0);
    if (r > 0)
        f->off += (uint64_t)r;
    return r;
}

/* a close by the process that asked to be told: it no longer is */
void mqueue_close(struct file *f)
{
    struct mqueue *q = mq_of(f->inode);
    if (q && q->notify_tgid == current->tgid)
        unnotify(q, 2);
    inode_drop(f->inode);
    f->inode = 0;
}

long mqueue_name(struct file *f, char *buf, size_t n)
{
    int k = ksnprintf(buf, n, "/%s", f->inode && f->inode->dname ? f->inode->dname : "");
    return k < (int)n ? k : (long)n;
}

/* /proc/sys/fs/mqueue */
int *mqueue_limit(int which)
{
    return &mq_lim[which];
}

/* a value root writes: in Linux's ranges (msg 1..65536, sizes 128..16M,
   queues 0 up), else EINVAL */
int mqueue_limit_ok(int which, int v)
{
    if (which == 0 || which == 3)
        return v >= 1 && v <= HARD_MSG;
    if (which == 1 || which == 4)
        return v >= 128 && v <= HARD_MSGSIZE;
    return v >= 0;
}
