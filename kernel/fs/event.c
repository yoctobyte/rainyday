/* Rainyday: files that are events, not data. eventfd (a counter), timerfd (a
   timer that counts its expiries), signalfd (signals read as records) and
   epoll (a set of descriptors to wait on). All wait on poll_chan, as poll
   does: whatever makes a file ready wakes it, and the timer tick wakes it
   when a timerfd expires.

   epoll: interest is by descriptor and file, as on Linux; an entry whose
   descriptor no longer names its file is passed over (Linux keeps it until
   the file is closed everywhere), and it goes when the file is closed
   everywhere: a new file at the old one's address is never taken for it.
   Edge-triggered entries are reported as level-triggered ones: a program
   that reads until EAGAIN, as the edge-triggered contract asks, sees the
   same, perhaps with a wakeup to spare. */
#include <stdint.h>
#include "asm/layout.h"
#include "../psi.h"
#include "../fs.h"
#include "../proc.h"
#include "../uabi.h"
#include "../endian.h"
#include "../ns.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"

/* an eventfd's count, changed by an interrupt handler too (eventfd_signal,
   0166): atomic on 64-bit machines; on the 32-bit one (xtensa, one CPU,
   no 64-bit atomics without libatomic) with its interrupts masked */
#if !defined(__xtensa__) && !defined(__XTENSA__)
static inline uint64_t count_xchg0(uint64_t *c) { return __atomic_exchange_n(c, 0, __ATOMIC_ACQ_REL); }
static inline uint64_t count_load(uint64_t *c) { return __atomic_load_n(c, __ATOMIC_ACQUIRE); }
static inline void count_add(uint64_t *c, uint64_t v) { __atomic_add_fetch(c, v, __ATOMIC_ACQ_REL); }
static inline void count_sub(uint64_t *c, uint64_t v) { __atomic_sub_fetch(c, v, __ATOMIC_ACQ_REL); }
#else
#include "asm/cpu.h"
static inline uint64_t count_xchg0(uint64_t *c)
{
    uint32_t ps = irq_save();
    uint64_t v = *c;
    *c = 0;
    irq_restore(ps);
    return v;
}
static inline uint64_t count_load(uint64_t *c)
{
    uint32_t ps = irq_save();
    uint64_t v = *c;
    irq_restore(ps);
    return v;
}
static inline void count_add(uint64_t *c, uint64_t v)
{
    uint32_t ps = irq_save();
    *c += v;
    irq_restore(ps);
}
static inline void count_sub(uint64_t *c, uint64_t v)
{
    uint32_t ps = irq_save();
    *c -= v;
    irq_restore(ps);
}
#endif

extern uint64_t boot_epoch;

#define O_NONBLOCK 04000
#define O_CLOEXEC  02000000

/* ---- eventfd ---- */

#define EFD_SEMAPHORE 1

struct eventfd {
    uint64_t count;
    int semaphore;
    void (*hook)(void *arg);    /* a kernel user's (KVM's irqfd): told at each signal, it takes the count */
    void *hook_arg;
};

int eventfd_hook(struct file *f, void (*fn)(void *arg), void *arg)
{
    struct eventfd *e = f->priv;
    if (fn && e->hook)
        return -EBUSY;
    e->hook = fn;
    e->hook_arg = arg;
    return 0;
}

uint64_t eventfd_take(struct file *f)
{
    struct eventfd *e = f->priv;
    uint64_t c = count_xchg0(&e->count);     /* (an interrupt handler's signal
                                                                         on another CPU: never lost) */
    if (c)
        wakeup(&poll_chan);             /* (a writer that waited for room) */
    return c;
}

/* ---- timerfd ---- */

#define TFD_TIMER_ABSTIME 1

struct timerfd {
    int clock;                  /* CLOCK_REALTIME 0, CLOCK_MONOTONIC 1, BOOTTIME 7 */
    uint64_t next;              /* the tick of the next expiry; 0: disarmed */
    uint64_t interval;          /* ticks; 0: once */
    uint64_t expired;           /* expiries not yet read */
    struct timerfd *link;       /* the armed ones */
};

static struct timerfd *armed;
static uint64_t first_expiry;   /* the earliest next among the armed, 0: none */

/* ---- signalfd ---- */

struct signalfd {
    uint64_t mask;
};

/* ---- epoll ---- */

#define EPOLLIN      0x001
#define EPOLLOUT     0x004
#define EPOLLERR     0x008
#define EPOLLHUP     0x010
#define EPOLLRDHUP   0x2000
#define EPOLLEXCLUSIVE (1U << 28)
#define EPOLLWAKEUP  (1U << 29)
#define EPOLLONESHOT (1U << 30)
#define EPOLLET      (1U << 31)

#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

struct epitem {
    int fd;
    struct file *file;
    uint32_t events;            /* what is asked, with EPOLLET and EPOLLONESHOT */
    uint64_t data;
    int disabled;               /* a one-shot entry that has fired */
    uint32_t told;              /* EPOLLET on a /proc file whose changes are told: what was
                                   reported and has not dropped since (a rise is news), */
    uint64_t gen;               /* and the file's count of changes when it was (a change is) */
    uint32_t rseen, wseen;      /* EPOLLET on other files: the file's EAGAINs when told */
    struct epitem *next;
};

struct epoll {
    struct epitem *items;
    int depth;                  /* in a poll of itself: epolls nested in a cycle */
    int linked;                 /* on the list below */
    struct epoll *link;
    uint64_t gen;               /* the check (ep_gen) its readiness was last found in, */
    int ready;                  /* and what it was: each epoll looked at once a check */
    uint64_t wgen;              /* the depth walk (ep_walk) it was last measured in, */
    int below, above;           /* and what was found (-2: not yet) */
};

/* epolls in epolls: at most EP_MAX_NESTS deep, as Linux (each level a
   kernel stack frame chain: a user's chain of a thousand overflowed the
   kernel stack; 0032). And a check (one epoll_wait, poll or select) looks
   at each nested epoll once, whatever the number of ways to it (dup'd
   entries fanned out: 2^n polls under the lock) */
#define EP_MAX_NESTS 4
static uint64_t ep_gen, ep_walk;
static int ep_active;
static int ep_below(struct epoll *ep, struct epoll *target, int lvl);
static int ep_above(struct epoll *ep, int lvl);

/* the epolls that have watched something: a file's last close takes its
   entries out of them (epoll_forget) */
static struct epoll *epolls;

/* ---- making them ---- */

static struct file *new_file(int kind, void *priv, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return 0;
    f->kind = kind;
    f->refs = 1;
    f->flags = 2 | (flags & O_NONBLOCK);        /* O_RDWR */
    f->priv = priv;
    return f;
}

long event_install(int kind, void *priv, int flags)
{
    struct file *f = new_file(kind, priv, flags);
    if (!f) {
        if (kind == FILE_INOTIFY)
            inotify_drop(priv);         /* (its user's count) */
        kfree(priv);
        return -ENOMEM;
    }
    int fd = fd_install(f, 0, flags & O_CLOEXEC);
    if (fd < 0)
        file_close(f);
    return fd;
}

long sys_eventfd2(uint64_t initval, int flags)
{
    if (flags & ~(EFD_SEMAPHORE | O_NONBLOCK | O_CLOEXEC))
        return -EINVAL;
    struct eventfd *e = kzalloc(sizeof *e);
    if (!e)
        return -ENOMEM;
    e->count = (uint32_t)initval;
    e->semaphore = flags & EFD_SEMAPHORE;
    return event_install(FILE_EVENTFD, e, flags);
}

/* the kernel adds one to an eventfd (a device's interrupt for a driver
   process; the caller holds the file); safe in an interrupt handler */
void eventfd_signal(struct file *f)
{
    struct eventfd *e = f->priv;
    if (count_load(&e->count) < UINT64_MAX - 1)
        count_add(&e->count, 1);    /* (from an interrupt handler: atomic, 0166) */
    if (e->hook) {
        e->hook(e->hook_arg);
        return;
    }
    poll_wake_key(e);
}

long sys_timerfd_create(int clock, int flags)
{
    if (clock != 0 && clock != 1 && clock != 7 && clock != 8 && clock != 9)
        return -EINVAL;
    if (flags & ~(O_NONBLOCK | O_CLOEXEC))
        return -EINVAL;
    struct timerfd *t = kzalloc(sizeof *t);
    if (!t)
        return -ENOMEM;
    t->clock = clock == 0 || clock == 8 ? 0 : 1;
    return event_install(FILE_TIMERFD, t, flags);
}

/* signalfd4: a new one (fd -1), or a new mask for one */
long sys_signalfd4(int fd, const uint64_t *mask, int flags)
{
    if (flags & ~(O_NONBLOCK | O_CLOEXEC))
        return -EINVAL;
    uint64_t m = *mask & ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
    if (fd != -1) {
        struct file *f = fd_get(fd);
        if (!f)
            return -EBADF;
        if (f->kind != FILE_SIGNALFD)
            return -EINVAL;
        ((struct signalfd *)f->priv)->mask = m;
        return fd;
    }
    struct signalfd *s = kzalloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    s->mask = m;
    return event_install(FILE_SIGNALFD, s, flags);
}

long sys_epoll_create1(int flags)
{
    if (flags & ~O_CLOEXEC)
        return -EINVAL;
    struct epoll *ep = kzalloc(sizeof *ep);
    if (!ep)
        return -ENOMEM;
    return event_install(FILE_EPOLL, ep, flags);
}

/* ---- timers ---- */

static void rearm(void)
{
    first_expiry = 0;
    for (struct timerfd *t = armed; t; t = t->link)
        if (!first_expiry || t->next < first_expiry)
            first_expiry = t->next;
}

static void unlink_timer(struct timerfd *t)
{
    for (struct timerfd **pp = &armed; *pp; pp = &(*pp)->link)
        if (*pp == t) {
            *pp = t->link;
            break;
        }
    t->link = 0;
}

/* count what has expired, by now */
static void timer_update(struct timerfd *t)
{
    if (!t->next || ticks < t->next)
        return;
    uint64_t n = 1;
    if (t->interval) {
        n += (ticks - t->next) / t->interval;
        t->next += n * t->interval;
    } else {
        t->next = 0;
        unlink_timer(t);
    }
    t->expired += n;
}

/* from the timer interrupt */
void event_tick(void)
{
    if (klog_grew())
        wakeup(&poll_chan);             /* (/dev/kmsg's readers: polled, they look again) */
    if (!first_expiry || ticks < first_expiry)
        return;
    for (struct timerfd *t = armed, *nx; t; t = nx) {
        nx = t->link;
        timer_update(t);
    }
    rearm();
    wakeup(&poll_chan);
}

static uint64_t to_ticks(int64_t sec, int64_t nsec)    /* rounded up */
{
    if (sec < 0)
        return 0;
    return (uint64_t)sec * HZ + ((uint64_t)nsec + 1000000000 / HZ - 1) / (1000000000 / HZ);
}

static void from_ticks(int64_t *ts, uint64_t t)
{
    ts[0] = (int64_t)(t / HZ);
    ts[1] = (int64_t)(t % HZ) * (1000000000 / HZ);
}

static void timer_get(struct timerfd *t, int64_t *its)
{
    timer_update(t);
    from_ticks(its, t->interval);
    /* the time left without the tick added for never early; 1 ns while due */
    uint64_t left = t->next > ticks ? t->next - ticks - 1 : 0;
    from_ticks(its + 2, left);
    if (t->next && !left)
        its[2] = 0, its[3] = 1;
}

/* its: interval, value (two timespecs), checked by the caller */
long sys_timerfd_settime(int fd, int flags, const int64_t *its, int64_t *old)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_TIMERFD)
        return -EINVAL;
    if (flags & ~3)                     /* ABSTIME, CANCEL_ON_SET */
        return -EINVAL;
    for (int i = 0; i < 4; i += 2)
        if (its[i] < 0 || its[i + 1] < 0 || its[i + 1] >= 1000000000)
            return -EINVAL;
    struct timerfd *t = f->priv;
    if (old)
        timer_get(t, old);
    unlink_timer(t);
    t->expired = 0;
    t->next = 0;
    t->interval = its[0] || its[1] ? to_ticks(its[0], its[1]) : 0;
    if (its[2] || its[3]) {
        if (flags & TFD_TIMER_ABSTIME) {
            /* the tick at or after the time: the clock reads the
               counter, so one more */
            int64_t sec = its[2], nsec = its[3];
            timens_apply(t->clock, &sec, &nsec, -1);    /* (the caller's time namespace's: the host's) */
            /* how far off by the clock as it reads now: the clocks run
               finer than the tick (a monotonic time taken as ticks since
               boot was late by the difference: LTP's timerfd01) */
            int64_t ns_, s_;
            clock_read_host(t->clock, &s_, &ns_);
            int64_t d = (sec - s_) * 1000000000 + (nsec - ns_);
            t->next = d > 0 ? ticks + to_ticks(d / 1000000000, d % 1000000000) + 1 : ticks;
        } else {
            t->next = ticks + to_ticks(its[2], its[3]) + 1;     /* never early */
        }
        if (!t->next)
            t->next = 1;
        t->link = armed;
        armed = t;
        timer_update(t);                /* an absolute time already past */
        if (t->expired)
            wakeup(&poll_chan);
    }
    rearm();
    return 0;
}

long sys_timerfd_gettime(int fd, int64_t *its)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_TIMERFD)
        return -EINVAL;
    timer_get(f->priv, its);
    return 0;
}

/* ---- readiness ---- */

static int signals_for(struct signalfd *s)
{
    return (current->sig_pending & s->mask) != 0;
}

static int epoll_ready(struct epoll *ep, struct epoll_event_k *out, int max);

int event_poll(struct file *f)
{
    switch (f->kind) {
    case FILE_INOTIFY:
        return inotify_poll(f);
    case FILE_PIDFD:
        return pidfd_poll(f);
    case FILE_MQUEUE:
        return mqueue_poll(f);
    case FILE_EVENTFD: {
        struct eventfd *e = f->priv;
        poll_key(e);                    /* (its changes: poll_wake_key(e)) */
        return (e->count ? POLLIN : 0) | (e->count < UINT64_MAX - 1 ? POLLOUT : 0);
    }
    case FILE_TIMERFD: {
        struct timerfd *t = f->priv;
        timer_update(t);
        return t->expired ? POLLIN : 0;
    }
    case FILE_SIGNALFD:
        return signals_for(f->priv) ? POLLIN : 0;
    case FILE_EPOLL: {
        struct epoll *ep = f->priv;
        poll_key_all();                 /* (its members' keys may go unlooked at: a cached answer) */
        if (!ep_active)
            ep_gen++;                   /* (a check begins here: poll, select) */
        if (ep->gen == ep_gen)
            return ep->ready ? POLLIN : 0;
        if (ep->depth || ep_active > EP_MAX_NESTS)
            return 0;                   /* a cycle; or deeper than may be made */
        int r = epoll_ready(ep, 0, 1);
        ep->gen = ep_gen, ep->ready = r;
        return r ? POLLIN : 0;
    }
    }
    return 0;
}

/* ---- reading and writing ---- */

/* wait for ready(f) (a POLL* bit), unless nonblocking */
static long wait_for(struct file *f, int bit)
{
    while (!(event_poll(f) & bit)) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
    }
    return 0;
}

struct signalfd_siginfo_k {
    uint32_t signo;
    int32_t err, code;
    uint32_t pid, uid;
    int32_t fd;
    uint32_t tid, band, overrun, trapno;
    int32_t status, value;
    uint64_t ptr, utime, stime, addr;
    uint16_t addr_lsb;
    uint8_t pad[46];
};
_Static_assert(sizeof(struct signalfd_siginfo_k) == 128, "signalfd_siginfo");

long event_read(struct file *f, void *buf, uint64_t n)
{
    long r;
    switch (f->kind) {
    case FILE_INOTIFY:
        return inotify_read(f, buf, n);
    case FILE_PIDFD:
        return -EINVAL;
    case FILE_MQUEUE:
        return mqueue_read(f, buf, n);
    case FILE_EVENTFD: {
        struct eventfd *e = f->priv;
        if (n < 8)
            return -EINVAL;
        if ((r = wait_for(f, POLLIN)) < 0)
            return r;
        uint64_t v = e->semaphore ? 1 : count_load(&e->count);
        count_sub(&e->count, v);     /* (an interrupt handler's signal meanwhile, on
                                                                   another CPU, stays: a driver's interrupt not lost) */
        memcpy(buf, &v, 8);
        poll_wake_key(e);                   /* a writer waiting for room */
        return 8;
    }
    case FILE_TIMERFD: {
        struct timerfd *t = f->priv;
        if (n < 8)
            return -EINVAL;
        if ((r = wait_for(f, POLLIN)) < 0)
            return r;
        memcpy(buf, &t->expired, 8);
        t->expired = 0;
        return 8;
    }
    case FILE_SIGNALFD: {
        struct signalfd *s = f->priv;
        if (n < sizeof(struct signalfd_siginfo_k))
            return -EINVAL;
        if ((r = wait_for(f, POLLIN)) < 0)
            return r;
        long got = 0;
        while (n - (uint64_t)got >= sizeof(struct signalfd_siginfo_k)) {
            struct ksiginfo k;
            int sig = signal_take(current, s->mask, &k);
            if (!sig)
                break;
            struct signalfd_siginfo_k si;
            memset(&si, 0, sizeof si);
            si.signo = (uint32_t)sig;
            si.code = k.code;
            if (k.code == SI_TIMER) {
                si.tid = (uint32_t)k.pid;
                si.overrun = (uint32_t)k.uid;
            } else {
                si.pid = (uint32_t)(k.vpid ? k.vpid : pid_vnr(k.pid));
                si.uid = (uint32_t)k.uid;
            }
            si.status = k.status;
            si.ptr = k.value;
            si.value = (int32_t)(CPU_BIG_ENDIAN && UWORD == 8 ? k.value >> 32 : k.value);       /* (a union: its first bytes) */
            si.addr = k.addr;
            memcpy((char *)buf + got, &si, sizeof si);
            got += (long)sizeof si;
        }
        return got;
    }
    }
    return -EINVAL;
}

long event_write(struct file *f, const void *buf, uint64_t n)
{
    if (f->kind != FILE_EVENTFD)
        return -EINVAL;
    struct eventfd *e = f->priv;
    if (n < 8)
        return -EINVAL;
    uint64_t v;
    memcpy(&v, buf, 8);
    if (v == UINT64_MAX)
        return -EINVAL;
    while (e->count > UINT64_MAX - 1 - v) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
    }
    count_add(&e->count, v);     /* (as eventfd_signal's, which may run meanwhile) */
    if (v && e->hook)
        e->hook(e->hook_arg);
    else if (v)
        poll_wake_key(e);
    return 8;
}

void event_close(struct file *f)
{
    if (f->kind == FILE_INOTIFY)
        inotify_drop(f->priv);
    if (f->kind == FILE_TIMERFD) {
        unlink_timer(f->priv);
        rearm();
    }
    if (f->kind == FILE_EPOLL) {
        struct epoll *ep = f->priv;
        for (struct epitem *it = ep->items, *nx; it; it = nx) {
            nx = it->next;
            it->file->watched--;
            kfree(it);
        }
        for (struct epoll **pp = &epolls; *pp; pp = &(*pp)->link)
            if (*pp == ep) {
                *pp = ep->link;
                break;
            }
    }
    kfree(f->priv);
}

/* the name /proc/<pid>/fd shows */
long event_name(struct file *f, char *buf, size_t n)
{
    if (f->kind == FILE_MQUEUE)
        return mqueue_name(f, buf, n);
    const char *what = f->kind == FILE_EVENTFD ? "[eventfd]" : f->kind == FILE_TIMERFD ? "[timerfd]" :
                       f->kind == FILE_SIGNALFD ? "[signalfd]" : f->kind == FILE_INOTIFY ? "inotify" :
                       f->kind == FILE_PIDFD ? "[pidfd]" :
                       "[eventpoll]";
    int k = ksnprintf(buf, n, "anon_inode:%s", what);
    return k < (int)n ? k : (long)n;
}

/* ---- epoll ---- */

long sys_epoll_ctl(int epfd, int op, int fd, const struct epoll_event_k *uev)
{
    /* copied in before the item is looked up: the read may sleep, and the
       item be deleted meanwhile (ticket 0023) */
    struct epoll_event_k ev0;
    memset(&ev0, 0, sizeof ev0);
    if (op != EPOLL_CTL_DEL && uev)
        memcpy(&ev0, uev, sizeof ev0);
    const struct epoll_event_k *ev = &ev0;
    struct file *ef = fd_get(epfd), *f = fd_get(fd);
    if (!ef || !f)
        return -EBADF;
    if (ef->kind != FILE_EPOLL || ef == f)
        return -EINVAL;
    if ((f->kind == FILE_INODE && !(f->inode && (f->inode->changes || f->inode->psi_res ||
                                                  cgroup_pressure_file(f->inode, 0, 0, 0)))) || f->kind == FILE_BLOCK ||
        f->kind == FILE_NULL || f->kind == FILE_ZERO || f->kind == FILE_FSCTX)
        return -EPERM;                  /* regular files and directories, as on Linux (but
                                           the /proc files whose changes are told, and the
                                           pressure files: their triggers, psi.c); and what
                                           has no poll there: /dev/null, /dev/zero, fsopen's */
    struct epoll *ep = ef->priv;
    struct epitem **pp = &ep->items;
    while (*pp && !((*pp)->fd == fd && (*pp)->file == f))
        pp = &(*pp)->next;
    struct epitem *it = *pp;
    switch (op) {
    case EPOLL_CTL_ADD:
        if (it)
            return -EEXIST;
        if (f->kind == FILE_EPOLL) {    /* refuse a loop, and a chain too deep (Linux's ELOOP) */
            struct epoll *child = f->priv;
            ep_walk++;
            int below = child == ep ? -1 : ep_below(child, ep, 0);
            if (below < 0 || ep_above(ep, 0) + 1 + below > EP_MAX_NESTS)
                return -ELOOP;
        }
        it = kzalloc(sizeof *it);
        if (!it)
            return -ENOMEM;
        it->fd = fd;
        it->file = f;
        it->events = ev->events;
        it->data = ev->data;
        it->gen = f->seen;              /* (a changing /proc file: what its open has told) */
        it->rseen = f->rblocked;
        it->wseen = f->wblocked;
        *pp = it;
        f->watched++;
        if (!ep->linked) {
            ep->linked = 1;
            ep->link = epolls;
            epolls = ep;
        }
        poll_wake_key(ep);
        return 0;
    case EPOLL_CTL_MOD:
        if (!it)
            return -ENOENT;
        it->events = ev->events;
        it->data = ev->data;
        it->disabled = 0;
        if (!(it->file->kind == FILE_INODE && it->file->inode && it->file->inode->changes))
            it->told = 0;               /* (looked at afresh, as Linux's: what is ready is told) */
        poll_wake_key(ep);
        return 0;
    case EPOLL_CTL_DEL:
        if (!it)
            return -ENOENT;
        *pp = it->next;
        it->file->watched--;
        kfree(it);
        return 0;
    }
    return -EINVAL;
}

/* f's last close: the entries that name it go (ticket 0023: they matched
   by address, and a file made later at the same address revived them) */
void epoll_forget(struct file *f)
{
    for (struct epoll *ep = epolls; ep && f->watched; ep = ep->link)
        for (struct epitem **pp = &ep->items; *pp;) {
            struct epitem *it = *pp;
            if (it->file != f) {
                pp = &it->next;
                continue;
            }
            *pp = it->next;
            f->watched--;
            kfree(it);
        }
}

/* how deep the epolls below ep go (0: none in it); -1 if target is among
   them (a loop). Stops past EP_MAX_NESTS: the answer is then "too deep" */
static int ep_mark(struct epoll *ep)
{
    if (ep->wgen != ep_walk)
        ep->wgen = ep_walk, ep->below = ep->above = -2;
    return 0;
}

static int ep_below(struct epoll *ep, struct epoll *target, int lvl)
{
    ep_mark(ep);
    if (ep->below != -2)
        return ep->below;               /* (each once a walk: fanned-out entries cost nothing more) */
    if (lvl > EP_MAX_NESTS)
        return lvl;
    int most = 0;
    for (struct epitem *j = ep->items; j; j = j->next) {
        if (j->file->kind != FILE_EPOLL)
            continue;
        struct epoll *c = j->file->priv;
        if (c == target)
            return -1;
        int d = ep_below(c, target, lvl + 1);
        if (d < 0)
            return -1;
        if (d + 1 > most)
            most = d + 1;
        if (most > EP_MAX_NESTS)
            break;
    }
    return ep->below = most;
}

/* how many epolls ep is nested in, the longest way up */
static int ep_above(struct epoll *ep, int lvl)
{
    ep_mark(ep);
    if (ep->above != -2)
        return ep->above;
    if (lvl > EP_MAX_NESTS)
        return lvl;
    int most = 0;
    for (struct epoll *e = epolls; e; e = e->link)
        for (struct epitem *j = e->items; j; j = j->next)
            if (j->file->kind == FILE_EPOLL && j->file->priv == ep) {
                int d = ep_above(e, lvl + 1) + 1;
                if (d > most)
                    most = d;
                break;
            }
    return ep->above = most;
}

/* the entries ready now, at most max, into out (0: just count them) */
static int epoll_ready(struct epoll *ep, struct epoll_event_k *out, int max)
{
    int got = 0;
    struct epitem *last = 0;            /* (the one that filled out) */
    if (!ep_active++)
        ep_gen++;                       /* (a check begins: epoll_wait) */
    ep->depth++;
    for (struct epitem *it = ep->items; it && got < max; it = it->next) {
        if (it->disabled || fd_peek(it->fd) != it->file)
            continue;
        struct inode *ci = it->file->kind == FILE_INODE && it->file->inode &&
                           it->file->inode->changes ? it->file->inode : 0;
        uint64_t now = ci ? *ci->changes : 0;
        /* a /proc file whose changes are told: counted per entry, not
           through file_poll (whose poll(2) count a nested epoll's look
           would take before the inner epoll_wait saw it) */
        int ev = ci ? POLLIN | POLLOUT | 0x40 | 0x100 | (now != it->gen ? POLLERR | POLLPRI : 0)
                    : file_poll(it->file);
        uint32_t want = (it->events & 0xFFFF) | EPOLLERR | EPOLLHUP;
        uint32_t r = (uint32_t)ev & want;
        if (ev & POLLHUP)
            r |= it->events & EPOLLRDHUP;
        if (ci && (it->events & EPOLLET)) {
            /* edge-triggered (the file is always readable, as Linux's): news
               is a change or a bit that rose, told once with what is ready
               then, as Linux's ready list. (Other files: level, which only
               tells more often.) */
            it->told &= r;
            if (now == it->gen && !(r & ~it->told))
                r = 0;                  /* nothing new */
            else if (out) {
                it->told = r;
                it->gen = now;
            }
        } else if (ci && out && r) {
            it->gen = now;              /* level: a change is told once too (Linux:
                                           until the file is read again) */
        } else if (!ci && (it->events & EPOLLET)) {
            /* edge-triggered: a bit is news when it rose since it was told,
               or when the program has met EAGAIN that way since (it took
               all there was, as an EPOLLET program does: what comes after
               is the next edge). Level-like before, a socket's EPOLLOUT was
               news on every wait: dbus-broker spun. */
            struct file *f = it->file;
            if (f->rblocked != it->rseen)
                it->told &= ~(uint32_t)(EPOLLIN | 0x40 | 0x002 | EPOLLRDHUP | EPOLLHUP | EPOLLERR);
            if (f->wblocked != it->wseen)
                it->told &= ~(uint32_t)(EPOLLOUT | 0x100 | 0x200 | EPOLLERR);
            it->told &= r;
            if (!(r & ~it->told))
                r = 0;                  /* nothing new */
            else if (out) {
                it->told = r;
                it->rseen = f->rblocked;
                it->wseen = f->wblocked;
            }
        }
        if (!r)
            continue;
        if (out) {
            out[got].events = r;
            out[got].data = it->data;
            if (it->events & EPOLLONESHOT)
                it->disabled = 1;
        }
        got++;
        last = it;
    }
    if (out && got == max && last && last->next) {
        /* out was filled before the list's end: the entries looked at go to
           its end, so the next wait starts with those not yet told (Linux
           rotates its ready list: none starved when more are ready than
           maxevents) */
        struct epitem *head = ep->items, *tail = last->next;
        while (tail->next)
            tail = tail->next;
        ep->items = last->next;
        last->next = 0;
        tail->next = head;
    }
    ep->depth--;
    ep_active--;
    return got;
}

/* events: checked by the caller for max entries; timeout in ticks, -1 forever */
long epoll_wait_k(int epfd, struct epoll_event_k *events, int max, int64_t timeout)
{
    struct file *ef = fd_get(epfd);
    if (!ef)
        return -EBADF;
    if (ef->kind != FILE_EPOLL || max <= 0)
        return -EINVAL;
    struct epoll *ep = ef->priv;
    uint64_t deadline = timeout > 0 ? ticks + (uint64_t)timeout : 0;
    for (;;) {
        /* into the kernel first, then out: a write to the user may sleep,
           and an item be deleted under a walk of the list (ticket 0023) */
        int cap = 0;
        for (struct epitem *it = ep->items; it && cap < max; it = it->next)
            cap++;
        struct epoll_event_k *k = kmalloc((uint64_t)(cap ? cap : 1) * sizeof *k);
        if (!k)
            return -ENOMEM;
        poll_key(ep);                   /* (epoll_ctl on it meanwhile: poll_wake_key(ep)) */
        int got = epoll_ready(ep, k, cap);
        if (got)
            memcpy(events, k, (uint64_t)got * sizeof *k);
        kfree(k);
        if (got || timeout == 0 || deadline_passed(deadline))
            return got;
        if (poll_sleep(deadline) < 0)
            return -EINTR;
    }
}
