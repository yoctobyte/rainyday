/* Rainyday: pipes. A ring buffer with a count of open read and write ends;
   readers and writers sleep on the pipe. Its size is the profile's
   (CONFIG_PIPE_SIZE: 64 KiB on a PC, as Linux's default; 4 KiB on a
   microcontroller), a power of two of at least PIPE_BUF. Data goes in and
   out in at most two copies, either side of the ring's end. A write of up
   to PIPE_BUF bytes goes in whole or waits (POSIX: never mixed with
   another writer's). */
#include "config.h"
#include "../fs.h"
#include "../proc.h"
#include "../kmalloc.h"
#include "../errno.h"
#include "../lib/string.h"
#include "../spin.h"
#include "../cred.h"
#include "asm/clock.h"
#include "asm/smp.h"

#define PIPE_SIZE CONFIG_PIPE_SIZE

/* /proc/sys/fs/pipe-max-size: an unprivileged user's pipes hold at most
   this (root sets it, a power of two from a page to the ring's size) */
static uint64_t pipe_max = PIPE_SIZE;

long pipe_max_size(long set)
{
    if (set >= 0) {
        uint64_t n = 4096;
        while (n < (uint64_t)set && n < PIPE_SIZE * 2)
            n <<= 1;
        if (n > PIPE_SIZE)
            return -EINVAL;             /* (more than the ring holds: not taken) */
        pipe_max = n;
    }
    return (long)pipe_max;
}
#define PIPE_BUF 4096
_Static_assert((PIPE_SIZE & (PIPE_SIZE - 1)) == 0 && PIPE_SIZE >= PIPE_BUF, "CONFIG_PIPE_SIZE");

struct pipe {
    char buf[PIPE_SIZE];
    uint64_t r, w;              /* total bytes read and written; w - r is the fill */
    int readers, writers;
    int finishing;              /* pipe_finish waits: not freed by the last reader */
    struct inode *ip;           /* a named pipe's inode */
    uint64_t ropens, wopens;    /* opens so far, for a FIFO open waiting on the other side */
    struct anon_own own;        /* one with no name: whose it is */
    uint64_t id;                /* its name in /proc (pipe:[id]) and fstat's st_ino */
    int polled;                 /* pipe_poll looked at it since the last poll wakeup */
    uint64_t cap;               /* what it holds at most: PIPE_SIZE, or less (F_SETPIPE_SZ) */
    int async_owner[2], async_sig[2];   /* O_ASYNC on its read end (0), write end (1): F_SETOWN's, F_SETSIG's */
    struct pipe_user *user;     /* whose pages it counts (pipe-user-pages-*), 0: none */
};

/* /proc/sys/fs/pipe-user-pages-soft and -hard, as Linux's: the pages of
   every pipe a user (the real uid of its maker) has. Past the soft limit
   an unprivileged user's new pipes get 2 pages and none grows; past the
   hard one (0: none) none is made (ENFILE). CAP_SYS_RESOURCE or
   CAP_SYS_ADMIN: no limit. The ring itself is always PIPE_SIZE here: what
   is cut is what a pipe holds, as Linux's */
struct pipe_user {
    uint32_t uid;
    uint64_t pages;
    struct pipe_user *next;
};
static struct pipe_user *pipe_users;
static uint64_t pipe_soft = 16384, pipe_hard;   /* (Linux's: 16 pages x 1024 files; no hard) */

long pipe_user_pages(int hard, long set)
{
    uint64_t *v = hard ? &pipe_hard : &pipe_soft;
    if (set >= 0)
        *v = (uint64_t)set;
    return (long)*v;
}

static int pipe_unprivileged(void)
{
    return !capable(CAP_SYS_RESOURCE) && !capable(CAP_SYS_ADMIN);
}

/* pages from old to new for the user; the user's total after */
static uint64_t pipe_account(struct pipe *pp, uint64_t old, uint64_t new)
{
    struct pipe_user *u = pp->user;
    if (!u) {
        /* not counted yet (none, or no memory for the count when it was
           made): from nothing. (Taking old off a user's count it never
           went on brought the count to 0 while other pipes still had it:
           freed under them, nomemtest.) */
        old = 0;
        uint32_t uid = current ? current->uid : 0;
        for (u = pipe_users; u && u->uid != uid; u = u->next)
            ;
        if (!u && (u = kzalloc(sizeof *u))) {
            u->uid = uid;
            u->next = pipe_users;
            pipe_users = u;
        }
        if (!u)
            return 0;                   /* (no memory for the count: as none past a limit) */
        pp->user = u;
    }
    u->pages += new - old;
    return u->pages;
}

static void pipe_free(struct pipe *pp)
{
    struct pipe_user *u = pp ? pp->user : 0;
    if (u && (u->pages -= pp->cap / 4096) == 0) {
        struct pipe_user **q = &pipe_users;
        while (*q != u)
            q = &(*q)->next;
        *q = u->next;
        kfree(u);
    }
    kfree(pp);
}

/* O_ASYNC: the owner of the end told (SIGIO, or F_SETSIG's signal), as
   Linux's kill_fasync: the read end's when data comes, the write end's
   when room does */
static void pipe_sigio(struct pipe *pp, int end)
{
    int o = pp->async_owner[end];
    if (!o)
        return;
    int sig = pp->async_sig[end] ? pp->async_sig[end] : SIGIO;
    struct proc *p = o > 0 ? proc_find(o) : 0;
    if (p)
        signal_send_process(p, sig);
    else if (o < 0)
        signal_send_group(-o, sig);
}

void pipe_async(struct pipe *pp, int end, int owner, int sig)
{
    pp->async_owner[end & 1] = owner;
    pp->async_sig[end & 1] = sig;
}

int poll_chan;

/* Pollers (poll, select, epoll) all sleep on poll_chan, so waking it wakes
   every one in the system. A pipe wakes them only if one looked at it
   (pipe_poll) since it last did: each poller looks at its files again,
   under the lock, before it sleeps, so none is missed. Waking them on
   every read and write made each 4 KiB through a pipe cost ~14 context
   switches on a live system (ssh, init, acpid, dhcp, drivers: ticket 0081). */
static void poll_wake(struct pipe *pp)
{
    if (pp->polled) {
        pp->polled = 0;
        poll_wake_key(pp);              /* (only its pollers: pipe_poll's key) */
    }
}

/* a number for a pipe or socket, as Linux's pipefs and sockfs inode
   numbers: what /proc shows of it instead of a kernel address */
uint64_t anon_ino_next(void)
{
    static uint64_t next = 1000;
    return ++next;
}

void anon_own_init(struct anon_own *o, uint32_t mode)
{
    o->uid = current ? current->fsuid : 0;
    o->gid = current ? current->fsgid : 0;
    o->mode = mode;
}

struct anon_own *pipe_own(struct pipe *pp)
{
    return &pp->own;
}

uint64_t pipe_id(struct pipe *pp)
{
    return pp->id;
}

/* n bytes from the ring at position at (a count of bytes, as r and w) */
static void ring_out(const struct pipe *pp, uint64_t at, char *dst, uint64_t n)
{
    uint64_t i = at % PIPE_SIZE, first = PIPE_SIZE - i < n ? PIPE_SIZE - i : n;
    memcpy(dst, pp->buf + i, first);
    memcpy(dst + first, pp->buf, n - first);
}

/* n bytes into the ring at position at */
static void ring_in(struct pipe *pp, uint64_t at, const char *src, uint64_t n)
{
    uint64_t i = at % PIPE_SIZE, first = PIPE_SIZE - i < n ? PIPE_SIZE - i : n;
    memcpy(pp->buf + i, src, first);
    memcpy(pp->buf, src + first, n - first);
}

/* a pipe with its fields zeroed but not its ring (64 KiB on a PC: only
   bytes between r and w are ever read, and those were written) */
static struct pipe *pipe_alloc(void)
{
    struct pipe *pp = kmalloc(sizeof *pp);
    if (pp)
        memset((char *)pp + sizeof pp->buf, 0, sizeof *pp - sizeof pp->buf);
    if (!pp)
        return 0;
    /* (an unprivileged user's: at most pipe-max-size, and past the soft
       limit 2 pages, as Linux's alloc_pipe_info) */
    pp->cap = pipe_max < PIPE_SIZE && !capable(CAP_SYS_RESOURCE) ? pipe_max : PIPE_SIZE;
    uint64_t total = pipe_account(pp, 0, pp->cap / 4096);
    if (pipe_soft && total > pipe_soft && pipe_unprivileged()) {
        uint64_t small = PIPE_SIZE < 8192 ? PIPE_SIZE : 8192;
        total = pipe_account(pp, pp->cap / 4096, small / 4096);
        pp->cap = small;
    }
    if (pipe_hard && total > pipe_hard && pipe_unprivileged()) {
        pipe_free(pp);
        return 0;
    }
    return pp;
}
_Static_assert(__builtin_offsetof(struct pipe, buf) == 0, "the ring first");

int pipe_create(struct file **rd, struct file **wr)
{
    struct pipe *pp = pipe_alloc();
    struct file *a = kzalloc(sizeof *a);
    struct file *b = kzalloc(sizeof *b);
    if (!pp || !a || !b) {
        int e = pp ? -ENOMEM : -ENFILE;     /* (no pipe: past the hard limit, Linux's ENFILE) */
        pipe_free(pp);
        kfree(a);
        kfree(b);
        return e;
    }
    pp->readers = pp->writers = 1;
    pp->id = anon_ino_next();
    anon_own_init(&pp->own, 0600);
    a->kind = b->kind = FILE_PIPE;
    a->refs = b->refs = 1;
    a->pipe = b->pipe = pp;
    a->flags = 0;                       /* O_RDONLY */
    b->flags = 1;                       /* O_WRONLY */
    b->pipe_write = 1;
    *rd = a;
    *wr = b;
    return 0;
}

/* CONFIG_BIGLOCK=n (0192): a reader about to sleep on an empty pipe stays
   awake a moment first, the big lock let go, watching the fill (a hint
   only: the loop looks again under the lock). A ping-pong's answer then
   comes without a sleep and two switches, as futex waits do (futex.c's
   wait_spin). The reader's file holds the pipe meanwhile */
#define PIPE_SPIN_NS 10000
static int pipe_spin_read(struct pipe *pp)
{
    if (!FINE_LOCKS || ncpu < 2 || !bkl_mine())
        return 0;
    struct proc *p = current;
    bkl_unlock();
    for (uint64_t until = clock_ns() + PIPE_SPIN_NS;
         __atomic_load_n(&pp->w, __ATOMIC_ACQUIRE) == __atomic_load_n(&pp->r, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&pp->writers, __ATOMIC_RELAXED) && !signal_pending(p) && clock_ns() < until; )
        cpu_relax();
    bkl_lock();
    return pp->w != pp->r || !pp->writers;
}

long pipe_read(struct pipe *pp, char *buf, uint64_t n, int nonblock)
{
    while (pp->w == pp->r) {
        if (pp->writers == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        /* a signal: EINTR only if the wait was for nothing (as Linux's
           wait_event: data or the last writer gone meanwhile is read; dnsmasq's
           lease helper exits, its SIGCHLD and the end of file together) */
        if (pipe_spin_read(pp))
            continue;                   /* (data or the end came meanwhile) */
        if (sleep_on(pp) < 0 && pp->w == pp->r && pp->writers)
            return -EINTR;
    }
    uint64_t done = pp->w - pp->r < n ? pp->w - pp->r : n;
    ring_out(pp, pp->r, buf, done);
    pp->r += done;
    wakeup(pp);
    poll_wake(pp);
    pipe_sigio(pp, 1);
    return (long)done;
}

long pipe_write(struct pipe *pp, const char *buf, uint64_t n, int nonblock)
{
    uint64_t done = 0;
    while (done < n) {
        if (pp->readers == 0) {
            signal_send(current, SIGPIPE);
            return done ? (long)done : -EPIPE;
        }
        uint64_t room = pp->cap - (pp->w - pp->r);
        if (room == 0 || (n <= PIPE_BUF && room < n)) {     /* (a small write: whole or not yet) */
            if (nonblock)
                return done ? (long)done : -EAGAIN;
            wakeup(pp);
            if (sleep_on(pp) < 0 && pp->readers && pp->cap - (pp->w - pp->r) == room)
                return done ? (long)done : -EINTR;  /* (room or no reader meanwhile: on, as Linux) */
            continue;
        }
        uint64_t k = n - done < room ? n - done : room;
        ring_in(pp, pp->w, buf + done, k);
        pp->w += k;
        done += k;
    }
    wakeup(pp);
    poll_wake(pp);
    pipe_sigio(pp, 0);
    return (long)done;
}

/* ---- for splice and tee ---- */

/* data there (1), or no writers and none (0), or -EAGAIN, -EINTR */
long pipe_wait_data(struct pipe *pp, int nonblock)
{
    while (pp->w == pp->r) {
        if (pp->writers == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(pp) < 0 && pp->w == pp->r && pp->writers)
            return -EINTR;
    }
    return 1;
}

/* room there: how much; or -EPIPE (and SIGPIPE), -EAGAIN, -EINTR */
long pipe_wait_room(struct pipe *pp, int nonblock)
{
    for (;;) {
        if (pp->readers == 0) {
            signal_send(current, SIGPIPE);
            return -EPIPE;
        }
        if (pp->w - pp->r < pp->cap)
            return (long)(pp->cap - (pp->w - pp->r));
        if (nonblock)
            return -EAGAIN;
        wakeup(pp);
        if (sleep_on(pp) < 0)
            return -EINTR;
    }
}

/* up to n bytes from the front, left there */
uint64_t pipe_peek(struct pipe *pp, char *buf, uint64_t n)
{
    uint64_t k = pp->w - pp->r < n ? pp->w - pp->r : n;
    ring_out(pp, pp->r, buf, k);
    return k;
}

/* tee: what in holds, copied into out, up to len; in keeps it */
long pipe_tee(struct pipe *in, struct pipe *out, uint64_t len, int nonblock)
{
    for (;;) {
        long r = pipe_wait_data(in, nonblock);
        if (r <= 0)
            return r;
        long room = pipe_wait_room(out, nonblock);
        if (room < 0)
            return room;
        uint64_t n = in->w - in->r;
        if (n > len)
            n = len;
        if (n > (uint64_t)room)
            n = (uint64_t)room;
        if (!n)
            continue;                   /* taken while this waited for room */
        for (uint64_t k = 0; k < n;) {   /* (in pieces that wrap in neither ring) */
            uint64_t i = (in->r + k) % PIPE_SIZE, o = (out->w + k) % PIPE_SIZE, m = n - k;
            if (m > PIPE_SIZE - i)
                m = PIPE_SIZE - i;
            if (m > PIPE_SIZE - o)
                m = PIPE_SIZE - o;
            memcpy(out->buf + o, in->buf + i, m);
            k += m;
        }
        out->w += n;
        wakeup(out);
        poll_wake(out);
        return (long)n;
    }
}

/* the writer has no more to say and waits until nobody reads it any longer
   (coredump.c), or until stop() says so; it closes its end afterwards */
void pipe_finish(struct pipe *pp, int (*stop)(void))
{
    pp->finishing = 1;
    pp->writers--;
    wakeup(pp);
    poll_wake(pp);
    while (pp->readers > 0 && !stop())
        sleep_nointr_until(pp, ticks + HZ / 10);
    pp->writers++;
    pp->finishing = 0;
}

/* write_end: 0 the read end, 1 the write end, 2 both (a FIFO opened O_RDWR) */
void pipe_close(struct pipe *pp, int write_end)
{
    if (write_end)
        pp->writers--;
    if (write_end != 1)
        pp->readers--;
    wakeup(pp);
    wakeup(&poll_chan);
    if (pp->readers == 0 && pp->writers == 0 && !pp->finishing) {
        if (pp->ip)
            pp->ip->fifo = 0;           /* unread data goes with the last close */
        pipe_free(pp);
    }
}

#define O_ACCMODE  3
#define O_NONBLOCK 04000

/* open a named pipe: a reader waits for a writer and the other way round,
   unless O_NONBLOCK (then a writer without readers gets ENXIO) or O_RDWR */
struct file *fifo_open(struct inode *ip, int flags, int *err)
{
    *err = 0;
    int acc = flags & O_ACCMODE, nonblock = (flags & O_NONBLOCK) != 0;
    struct pipe *pp = ip->fifo;
    if (!pp) {
        pp = pipe_alloc();
        if (!pp) {
            *err = -ENOMEM;
            return 0;
        }
        pp->id = anon_ino_next();
        pp->ip = ip;
        ip->fifo = pp;
    }
    if (acc == 1 && nonblock && pp->readers == 0) {
        if (pp->writers == 0) {
            ip->fifo = 0;
            pipe_free(pp);
        }
        *err = -ENXIO;
        return 0;
    }
    struct file *f = kzalloc(sizeof *f);
    if (!f) {
        if (pp->readers == 0 && pp->writers == 0) {
            ip->fifo = 0;
            pipe_free(pp);
        }
        *err = -ENOMEM;
        return 0;
    }
    f->kind = FILE_PIPE;
    f->refs = 1;
    f->flags = flags;
    f->pipe = pp;
    f->inode = ip;
    f->pipe_write = acc == 0 ? 0 : acc == 1 ? 1 : 2;
    if (acc != 1) {
        pp->readers++;
        pp->ropens++;
    }
    if (acc != 0) {
        pp->writers++;
        pp->wopens++;
    }
    if (acc == 0 && pp->writers == 0)
        f->fifo_waited = pp->wopens + 1;
    wakeup(pp);
    wakeup(&poll_chan);
    if (acc == 2 || nonblock)
        return f;
    /* an anonymous pipe reopened through /proc/<pid>/fd (bash's <(cmd):
       /dev/fd/63) waits for nobody, as Linux's fifo_open (!is_pipe): a
       writer gone already leaves its data and then end of file (cat
       <(echo hi) hung, systemd's test-sysusers.sh with it) */
    if (pp->ip != ip)
        return f;
    /* a named pipe: wait for the other side to have opened */
    uint64_t seen = acc == 0 ? pp->wopens : pp->ropens;
    while (acc == 0 ? (pp->writers == 0 && pp->wopens == seen)
                    : (pp->readers == 0 && pp->ropens == seen)) {
        if (sleep_on(pp) < 0) {
            file_close(f);
            *err = -EINTR;
            return 0;
        }
    }
    return f;
}

/* waited: a FIFO's reader opened (O_NONBLOCK) while it had no writer, the
   opens to write then + 1: no hang-up until one has come, as Linux (crun's
   container waits so for "start"; told of a hang-up at once, it span) */
int pipe_poll(struct pipe *pp, int write_end, uint64_t waited)
{
    int ev = 0;
    pp->polled = 1;
    poll_key(pp);
    if (write_end == 2) {               /* a FIFO open both ways */
        if (pp->w != pp->r)
            ev |= POLLIN;
        if (pp->cap - (pp->w - pp->r) >= PIPE_BUF)
            ev |= POLLOUT;
        return ev;
    }
    if (write_end) {
        if (pp->readers == 0)
            ev |= POLLERR;
        else if (pp->cap - (pp->w - pp->r) >= PIPE_BUF)
            ev |= POLLOUT;                /* (room for a PIPE_BUF write whole, as write takes it: Linux's free slot) */
    } else {
        if (pp->w != pp->r)
            ev |= POLLIN;
        if (pp->writers == 0 && waited != pp->wopens + 1)
            ev |= POLLHUP;
    }
    return ev;
}

/* F_GETPIPE_SZ, F_SETPIPE_SZ: what it holds. A size asked is rounded up to
   a power of two of pages, as Linux's; up to the ring's own (PIPE_SIZE):
   more is EPERM, as Linux's past pipe-max-size for a user (its ring is
   fixed here); less than it holds now is EBUSY. Its new size returned. */
/* what waits in it to be read (FIONREAD) */
uint64_t pipe_fill(struct pipe *pp)
{
    return pp->w - pp->r;
}

long pipe_size(struct pipe *pp, int set, uint64_t want)
{
    if (!set)
        return (long)pp->cap;
    want = (uint32_t)want;              /* (an unsigned int, as Linux's) */
    if (want > (1ull << 31))
        return -EINVAL;                 /* (Linux's round_pipe_size: none so big) */
    uint64_t n = PIPE_BUF;
    while (n < want && n < PIPE_SIZE * 2)
        n <<= 1;
    if (n > PIPE_SIZE || (n > pp->cap && n > pipe_max && !capable(CAP_SYS_RESOURCE)))
        return -EPERM;
    if (pp->w - pp->r > n)
        return -EBUSY;
    uint64_t total = pipe_account(pp, pp->cap / 4096, n / 4096);
    if (n > pp->cap && ((pipe_hard && total > pipe_hard) || (pipe_soft && total > pipe_soft)) && pipe_unprivileged()) {
        pipe_account(pp, n / 4096, pp->cap / 4096);
        return -EPERM;
    }
    pp->cap = n;
    wakeup(pp);
    wakeup(&poll_chan);
    return (long)n;
}
