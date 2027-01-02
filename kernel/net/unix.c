/* Rainyday: AF_UNIX sockets. Stream sockets carry bytes through a ring in the
   receiving socket; datagram and seqpacket sockets carry whole messages
   through its datagram queue. Names live in the filesystem (a socket
   inode) or, starting with a NUL byte, in the abstract namespace. */
#include <stdint.h>
#include "socket.h"
#include "../landlock.h"
#include "../kprintf.h"
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../uaccess.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../random.h"
#include "../cred.h"
#include "../ns.h"
#include "net.h"

#define URING     65536
#define UQ_MAX    64
#define UNIX_PATH 108

struct sockaddr_un_k {
    uint16_t family;
    char path[UNIX_PATH];
};

static struct socket *unix_socks;   /* every AF_UNIX socket, to find names */
static void unix_release(struct socket *s);

/* /proc/net/unix */
long unix_proc(char *buf, size_t n)
{
    long len = ksnprintf(buf, n, "Num       RefCount Protocol Flags    Type St Inode Path\n");
    for (struct socket *s = unix_socks; s && len < (long)n; s = s->unext) {
        if (s->net != net_now())
            continue;                   /* (the reader's namespace's, as Linux: the second audit) */
        int type = s->type == 2 ? 2 : s->type == 5 ? 5 : 1;     /* DGRAM, SEQPACKET, STREAM */
        int st = s->listening ? 1 : s->peer ? 3 : 1;           /* unconnected, connected */
        /* (Num: no address, as Linux's %pK without CAP_SYSLOG; Inode: its id) */
        len += ksnprintf(buf + len, n - (size_t)len, "%016llx: %08X %08X %08X %04X %02X %5llu",
                         0ULL, 2, 0, s->listening ? 0x10000 : 0, type, st, s->id);
        if (s->unamelen && len < (long)n) {
            char name[110];
            uint32_t k = s->unamelen < 109 ? s->unamelen : 109;
            memcpy(name, s->uname, k);
            name[k] = 0;
            if (name[0] == 0)
                name[0] = '@';          /* an abstract name */
            len += ksnprintf(buf + len, n - (size_t)len, " %s", name);
        }
        if (len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len, "\n");
    }
    return len < (long)n ? len : (long)n;
}

/* who connects while a listener's queue is full sleeps on it: woken by any accept or listener's close */
static int room_chan;

static void poke(struct socket *s)
{
    wakeup(s);
    sock_poll_wake(s);
}

static int is_stream(struct socket *s)
{
    return s->type == SOCK_STREAM;
}

struct socket *unix_new(int type)
{
    struct socket *s = kzalloc(sizeof *s);
    if (!s)
        return 0;
    s->id = anon_ino_next();
    s->domain = AF_UNIX;
    s->type = type;
    s->net = net_now();
    s->ll_domain = landlock_hold(current ? current->landlock : 0);
    anon_own_init(&s->own, 0777);
    net_hold(s->net);
    /* (a stream socket's ring: at its first byte, so the connections
       queued for accept cost little) */
    static uint64_t serials;
    s->serial = ++serials;
    s->unext = unix_socks;
    unix_socks = s;
    return s;
}

/* s, if it is still open: a socket remembered across a sleep may have been
   closed and freed meanwhile, its memory another socket's (ticket 0023) */
static struct socket *still_open(struct socket *s, uint64_t serial)
{
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o == s && o->serial == serial)
            return o;
    return 0;
}

/* descriptors in flight, by the sender's real uid (Linux's
   user->unix_inflight): a user may have about RLIMIT_NOFILE of them. One
   record per user with some in flight, made on the first, freed with the
   last (no fixed table: a full one would refuse the next user) */
struct inflight {
    struct inflight *next;
    uint32_t uid;
    int n;
};
static struct inflight *inflight_users;
static int inflight_total;
static void unix_gc(void);

static int *inflight_of(uint32_t uid, int make)
{
    for (struct inflight *u = inflight_users; u; u = u->next)
        if (u->uid == uid)
            return &u->n;
    if (!make)
        return 0;
    struct inflight *u = kmalloc(sizeof *u);
    if (!u)
        return 0;
    u->uid = uid;
    u->n = 0;
    u->next = inflight_users;
    inflight_users = u;
    return &u->n;
}

/* the user's record goes when nothing of theirs is in flight */
static void inflight_drop(uint32_t uid)
{
    for (struct inflight **pp = &inflight_users; *pp; pp = &(*pp)->next)
        if ((*pp)->uid == uid) {
            struct inflight *u = *pp;
            if (u->n <= 0) {
                *pp = u->next;
                kfree(u);
            }
            return;
        }
}

long urights_charge(struct urights *r)
{
    if (inflight_total)
        unix_gc();                      /* (cycles count against nobody) */
    uint32_t uid = current->uid;
    int *n = inflight_of(uid, 0);
    int exempt = capable(CAP_SYS_RESOURCE) || capable(CAP_SYS_ADMIN);
    if (!exempt && n && (uint64_t)*n > current->rlim[7].cur)
        return -ETOOMANYREFS;           /* (as Linux: the count before this send) */
    if (!n && !(n = inflight_of(uid, 1)))
        return exempt ? 0 : -ENOMEM;    /* (no memory to count it) */
    *n += r->n;
    r->uid = uid;
    r->charged = r->n;
    inflight_total += r->n;
    return 0;
}

void urights_free(struct urights *r)
{
    while (r) {
        struct urights *next = r->next;
        if (r->charged) {
            int *n = inflight_of(r->uid, 0);
            if (n) {
                *n -= r->charged;
                inflight_drop(r->uid);
            }
            inflight_total -= r->charged;
            r->charged = 0;
        }
        for (int i = 0; i < r->n; i++)
            file_close(r->f[i]);
        kfree(r);
        r = next;
    }
}

static void drop_queue(struct socket *s)
{
    while (s->rq_head) {
        struct dgram *d = s->rq_head;
        s->rq_head = d->next;
        urights_free(d->rights);
        kfree(d);
    }
    s->rq_tail = 0;
    s->rq_count = 0;
    urights_free(s->rights);
    s->rights = 0;
    while (s->cmarks) {
        struct credmark *m = s->cmarks;
        s->cmarks = m->next;
        kfree(m);
    }
    s->ncmarks = 0;
}

/* a stream's bytes are marked with their writer where it changes (as
   Linux's skbs carry theirs): the connection's own creds were given for
   all, whoever had the descriptor since (the second audit's low list).
   0, or -EAGAIN: MAXCMARKS changes not yet read (the writer waits); -ENOMEM */
#define MAXCMARKS 32
static int cred_mark(struct socket *p, const struct unix_cred *cr)
{
    if (!p->passcred)
        return 0;                       /* (marks are read only with SO_PASSCRED: else its peer's) */
    struct credmark *last = p->cmarks;
    while (last && last->next)
        last = last->next;
    if (last && last->pid == cr->pid && last->uid == cr->uid && last->gid == cr->gid)
        return 0;
    if (p->ncmarks >= MAXCMARKS)
        return -EAGAIN;
    struct credmark *m = kmalloc(sizeof *m);
    if (!m)
        return -ENOMEM;                 /* (not a wait: with nothing unread no reader ends it) */
    m->next = 0;
    m->at = p->rtail;
    m->pid = cr->pid;
    m->uid = cr->uid;
    m->gid = cr->gid;
    if (last)
        last->next = m;
    else
        p->cmarks = m;
    p->ncmarks++;
    return 0;
}

/* the marks a read has passed let go (the last kept: it may go on) */
static void cred_pass(struct socket *s)
{
    while (s->cmarks && s->cmarks->next && s->cmarks->next->at <= s->rhead) {
        struct credmark *m = s->cmarks;
        s->cmarks = m->next;
        kfree(m);
        s->ncmarks--;
    }
}

/* ---- the collector of descriptor cycles ----
   A socket sent over itself, or two sent over each other, and then closed
   by every process, is held only by its own queues: nobody can receive
   it again. Linux's garbage collector, in small: a socket is a candidate
   when every reference to its file is in flight (in some socket's queue);
   it is live when some live socket's queue holds it (a socket a process
   has open is live, and so are the connections in a live listener's
   queue). What is a candidate and not live is let go: its queues (and its
   unaccepted connections') are emptied, which closes the cycle's files. */

#define GC_ROOT   1                     /* open by someone outside the queues */
#define GC_CAND   2                     /* every reference in flight */
#define GC_EMBRYO 3                     /* in a listener's queue, not accepted */
#define GC_LIVE   4

static int gc_running, closing;

static struct socket *unix_of(struct file *f)
{
    return f && f->kind == FILE_SOCKET && f->sock && f->sock->domain == AF_UNIX ? f->sock : 0;
}

/* each descriptor in flight in s's own queues */
static void gc_each(struct socket *s, void (*fn)(struct file *f, struct socket **work),
                    struct socket **work)
{
    for (struct urights *r = s->rights; r; r = r->next)
        for (int i = 0; i < r->n; i++)
            fn(r->f[i], work);
    for (struct dgram *d = s->rq_head; d; d = d->next)
        for (struct urights *r = d->rights; r; r = r->next)
            for (int i = 0; i < r->n; i++)
                fn(r->f[i], work);
}

static void gc_count(struct file *f, struct socket **work)
{
    (void)work;
    struct socket *u = unix_of(f);
    if (u) {
        u->gc_file = f;
        u->gc_inflight++;
    }
}

static void gc_live(struct socket *u, struct socket **work)
{
    if (u->gc_state == GC_LIVE)
        return;
    u->gc_state = GC_LIVE;
    u->gc_next = *work;
    *work = u;
}

static void gc_reach(struct file *f, struct socket **work)
{
    struct socket *u = unix_of(f);
    if (u && u->gc_state == GC_CAND)
        gc_live(u, work);
}

/* s's descriptors in flight, taken off its queues (onto *list) */
static void gc_take(struct socket *s, struct urights **list)
{
    struct urights **tail = list;
    while (*tail)
        tail = &(*tail)->next;
    *tail = s->rights;
    s->rights = 0;
    for (struct dgram *d = s->rq_head; d; d = d->next) {
        while (*tail)
            tail = &(*tail)->next;
        *tail = d->rights;
        d->rights = 0;
    }
}

/* runs without sleeping, under the big lock: nothing changes under it */
static void unix_gc(void)
{
    if (gc_running || !inflight_total)
        return;
    gc_running = 1;
    for (struct socket *o = unix_socks; o; o = o->unext) {
        o->gc_file = 0;
        o->gc_inflight = 0;
        o->gc_state = GC_ROOT;
    }
    for (struct socket *o = unix_socks; o; o = o->unext) {
        gc_each(o, gc_count, 0);
        for (struct socket *c = o->acc_head; c; c = c->acc_next)
            c->gc_state = GC_EMBRYO;
    }
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o->gc_file && o->gc_inflight >= o->gc_file->refs && o->gc_state == GC_ROOT)
            o->gc_state = GC_CAND;
    struct socket *work = 0;
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o->gc_state == GC_ROOT)
            gc_live(o, &work);
    while (work) {
        struct socket *o = work;
        work = o->gc_next;
        gc_each(o, gc_reach, &work);
        for (struct socket *c = o->acc_head; c; c = c->acc_next)
            gc_live(c, &work);
    }
    struct urights *dead = 0;
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o->gc_state == GC_CAND) {
            gc_take(o, &dead);
            for (struct socket *c = o->acc_head; c; c = c->acc_next)
                gc_take(c, &dead);
        }
    urights_free(dead);                 /* (the cycle's sockets close here) */
    gc_running = 0;
}

void unix_close(struct socket *s)
{
    closing++;
    if (s->listening)
        wakeup(&room_chan);             /* (who waits for room there: ECONNREFUSED) */
    unix_release(s);
    if (--closing == 0)
        unix_gc();                      /* (as Linux: a release may leave a cycle behind) */
}

/* p's peer s goes: its name stays p's peer's (getpeername, as Linux; none
   when there is no memory for it) */
static void peer_left(struct socket *p, struct socket *s)
{
    p->peer = 0;
    p->peer_gone = 1;
    kfree(p->gone_name);
    p->gone_len = 0;
    p->gone_name = s->unamelen ? kmalloc(s->unamelen) : 0;
    if (p->gone_name) {
        memcpy(p->gone_name, s->uname, s->unamelen);
        p->gone_len = s->unamelen;
    }
}

static void unix_release(struct socket *s)
{
    /* connections nobody accepted */
    while (s->acc_head) {
        struct socket *c = s->acc_head;
        s->acc_head = c->acc_next;
        if (c->peer) {
            peer_left(c->peer, c);
            poke(c->peer);
        }
        c->peer = 0;
        unix_close(c);
    }
    if (s->peer) {
        struct socket *p = s->peer;
        if (p->peer == s)
            peer_left(p, s);
        poke(p);
    }
    /* datagram sockets connected to this one forget it */
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o->peer == s) {
            peer_left(o, s);
            poke(o);
        }
    for (struct socket **pp = &unix_socks; *pp; pp = &(*pp)->unext)
        if (*pp == s) {
            *pp = s->unext;
            break;
        }
    poke(s);
    drop_queue(s);
    if (s->uinode)
        inode_drop(s->uinode);
    kfree(s->ring);
    kfree(s->gone_name);
    net_put(s->net);
    landlock_put(s->ll_domain);
    kfree(s);
}

/* ---- names ---- */

/* sockaddr_un from user memory: the name bytes (a path, or an abstract
   name starting with NUL) */
static int get_name(unsigned long addr, uint64_t len, char *name, uint32_t *nlen)
{
    struct sockaddr_un_k sa;
    if (len < 2 || len > sizeof sa)
        return -EINVAL;
    if (copy_from_user(&sa, addr, len))
        return -EFAULT;
    if (sa.family != AF_UNIX)
        return -EAFNOSUPPORT;
    uint32_t n = (uint32_t)len - 2;
    if (n == 0)
        return -EINVAL;
    if (sa.path[0]) {                   /* a path: up to its NUL */
        uint32_t k = 0;
        while (k < n && sa.path[k])
            k++;
        n = k;
    }
    memcpy(name, sa.path, n);
    name[n] = 0;
    *nlen = n;
    return 0;
}

/* (the name is taken before the user's memory is touched: a copy may
   sleep, and a peer's name go with it) */
static int put_name(unsigned long addr, unsigned long lenp, const char *name, uint32_t nlen)
{
    if (!addr)
        return 0;
    struct sockaddr_un_k sa;
    memset(&sa, 0, sizeof sa);
    sa.family = AF_UNIX;
    memcpy(sa.path, name, nlen);
    uint32_t full = 2 + nlen + (nlen && name[0] ? 1 : 0);
    uint32_t len;
    if (get_user(len, lenp))
        return -EFAULT;
    uint32_t k = len < full ? len : full;
    if (k > sizeof sa)
        k = sizeof sa;                  /* (a 108-byte path has no room for its NUL) */
    if (copy_to_user(addr, &sa, k))
        return -EFAULT;
    return put_user(full, lenp);
}

static struct socket *find_name(const char *name, uint32_t nlen, int *err)
{
    *err = -ECONNREFUSED;
    if (name[0] == 0) {
        for (struct socket *o = unix_socks; o; o = o->unext)
            if (o->unamelen == nlen && memcmp(o->uname, name, nlen) == 0 && !o->uname_copy &&
                o->net == net_now())    /* (abstract names are the namespace's; an accepted
                                           socket's copy of its listener's is not one) */
                return o;
        return 0;
    }
    struct inode *ip;
    int r = fs_lookup(current->cwd, name, &ip);
    if (r < 0) {
        *err = r;
        return 0;
    }
    if ((ip->mode & S_IFMT) != S_IFSOCK)
        return 0;
    /* connect and sendto need write permission on the socket file, as
       Linux's: a 0600 daemon socket is its owner's */
    if ((r = may(ip, 2)) < 0) {
        *err = r;
        return 0;
    }
    for (struct socket *o = unix_socks; o; o = o->unext)
        if (o->uinode == ip)
            return o;
    return 0;
}

/* bind with only the family (its length 2): Linux's autobind, an abstract
   name of five hex digits no other socket has */
static long unix_autobind(struct socket *s)
{
    if (s->unamelen)
        return 0;                       /* (bound already: kept, as Linux) */
    static uint32_t next;
    if (!next)
        random_bytes(&next, sizeof next);
    for (int tries = 0; tries < 0x100000; tries++) {
        char name[6];
        name[0] = 0;
        uint32_t v = next++ & 0xFFFFF;
        for (int i = 5; i >= 1; i--, v >>= 4)
            name[i] = "0123456789abcdef"[v & 15];
        int err;
        if (find_name(name, 6, &err))
            continue;
        memcpy(s->uname, name, 6);
        s->unamelen = 6;
        return 0;
    }
    return -ENOSPC;                     /* (every name taken: as Linux) */
}

long unix_bind(struct socket *s, uint64_t addr, uint64_t len)
{
    char name[UNIX_PATH + 1];
    uint32_t nlen;
    if (len == 2) {
        uint16_t fam;
        if (copy_from_user(&fam, addr, 2))
            return -EFAULT;
        if (fam != AF_UNIX)
            return -EINVAL;
        return unix_autobind(s);
    }
    int r = get_name(addr, len, name, &nlen);
    if (r < 0)
        return r;
    if (s->unamelen)
        return -EINVAL;
    if (name[0] == 0) {
        int err;
        if (find_name(name, nlen, &err))
            return -EADDRINUSE;
    } else {
        if ((r = landlock_parent(current->cwd, name, LL_MAKE_SOCK)) < 0)
            return r;
        r = fs_mknod(current->cwd, name, S_IFSOCK | (s->own.mode & 0777 & ~current->umask), 0);
        if (r == -EEXIST)
            return -EADDRINUSE;
        if (r < 0)
            return r;
        struct inode *ip;
        if (fs_lookup(current->cwd, name, &ip) < 0)
            return -ENOENT;
        if (s->unamelen || s->uinode) {
            fs_unlink(current->cwd, name);      /* (another thread bound it while
                                                   mknod slept: as Linux, EINVAL) */
            return -EINVAL;
        }
        s->uinode = ip;
        inode_hold(s->uinode);          /* (compared by address: it must not go first) */
    }
    memcpy(s->uname, name, nlen);
    s->unamelen = nlen;
    return 0;
}

/* the caller's supplementary groups, as SO_PEERGROUPS will tell them */
static void my_groups(uint32_t *g, int *n)
{
    int k = current->ngroups;
    if (k > 32)
        k = 32;
    memcpy(g, current->groups, (size_t)k * 4);
    *n = k;
}

long unix_listen(struct socket *s, int backlog)
{
    if (s->type == SOCK_DGRAM)
        return -EOPNOTSUPP;
    if (!s->unamelen || s->connected)
        return -EINVAL;                 /* (no name to connect to, or an end of a connection) */
    wakeup(&room_chan);                 /* (the backlog may be more now) */
    s->listening = 1;
    s->owner_pid = current->tgid;
    s->owner_uid = current->euid;
    s->owner_gid = current->egid;
    my_groups(s->owner_groups, &s->owner_ngroups);
    s->backlog = backlog < 0 || backlog > 4096 ? 4096 : backlog;    /* (Linux's somaxconn: 4096) */
    return 0;
}

static void pair_up(struct socket *a, struct socket *b)
{
    a->peer = b;
    b->peer = a;
    a->peer_pid = current->tgid;
    b->peer_pid = current->tgid;
    a->peer_uid = b->peer_uid = current->euid;
    a->peer_gid = b->peer_gid = current->egid;
    my_groups(a->peer_groups, &a->peer_ngroups);
    my_groups(b->peer_groups, &b->peer_ngroups);
    a->connected = b->connected = 1;
}

long unix_connect(struct socket *s, uint64_t addr, uint64_t len, int nonblock)
{
    char name[UNIX_PATH + 1];
    uint32_t nlen;
    int r = get_name(addr, len, name, &nlen);
    if (r < 0)
        return r;
    int err;
    uint64_t until = 0;
    struct socket *t;
again:
    t = find_name(name, nlen, &err);
    if (!t || t->type != s->type)
        return t ? -EPROTOTYPE : err;
    if (!name[0] && (r = landlock_scope_unix(t->ll_domain)) < 0)
        return r;                       /* (an abstract name outside the Landlock scope) */
    if (s->type == SOCK_DGRAM) {
        s->peer = t;
        s->connected = 1;
        return 0;
    }
    if (s->connected)
        return -EISCONN;
    if (s->listening)
        return -EINVAL;
    if (!t->listening || t->shut_rd)
        return -ECONNREFUSED;
    if (t->nq > t->backlog) {           /* (one more than listen said, as Linux) */
        if (nonblock)
            return -EAGAIN;
        r = sock_wait(s, &room_chan, &until, 1);
        if (r < 0)
            return r;
        goto again;                     /* (the listener may be another by now, or gone) */
    }
    /* the server's end, waiting in the listener's queue for accept */
    struct socket *c = unix_new(s->type);
    if (!c)
        return -ENOMEM;
    pair_up(s, c);
    s->peer_pid = t->owner_pid;     /* the client learns the server's ids, */
    s->peer_uid = t->owner_uid;
    s->peer_gid = t->owner_gid;
    s->peer_ngroups = t->owner_ngroups;
    memcpy(s->peer_groups, t->owner_groups, sizeof s->peer_groups);
    c->peer_pid = current->tgid;     /* and the server's end the client's */
    c->peer_uid = current->euid;
    c->peer_gid = current->egid;
    my_groups(c->peer_groups, &c->peer_ngroups);
    memcpy(c->uname, t->uname, t->unamelen);
    c->unamelen = t->unamelen;
    c->uname_copy = 1;
    if (t->acc_tail)
        t->acc_tail->acc_next = c;
    else
        t->acc_head = c;
    t->acc_tail = c;
    t->nq++;
    poke(t);
    return 0;
}

struct socket *unix_accept(struct socket *s, int nonblock, int *err)
{
    *err = 0;
    if (!s->listening) {
        *err = -EINVAL;
        return 0;
    }
    uint64_t until = 0;
    while (!s->acc_head) {
        if (s->shut_rd) {               /* (shut down, by another thread as may be: none comes) */
            *err = -EINVAL;
            return 0;
        }
        if (nonblock) {
            *err = -EAGAIN;
            return 0;
        }
        int w = sock_wait(s, s, &until, 0);
        if (w < 0) {
            *err = w;
            return 0;
        }
    }
    struct socket *c = s->acc_head;
    s->acc_head = c->acc_next;
    if (!s->acc_head)
        s->acc_tail = 0;
    c->acc_next = 0;
    s->nq--;
    wakeup(&room_chan);
    return c;
}

long unix_socketpair(int type, struct socket **a, struct socket **b)
{
    if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET)
        return -EINVAL;
    *a = unix_new(type);
    *b = *a ? unix_new(type) : 0;
    if (!*b) {
        if (*a)
            unix_close(*a);
        return -ENOMEM;
    }
    pair_up(*a, *b);
    return 0;
}

/* recvfrom's and recvmsg's sender, as Linux's unix_copy_addr: the name of
   the socket that sent it, gone since or not (a server answers a bound
   client's datagram by it: wpa_supplicant's control socket); none (length
   0) for an unnamed one (a socketpair: systemd's dhcp6 tests tell it by
   namelen 0). At most room bytes to uaddr; the full length. */
uint32_t unix_sender(const struct unix_from *p, unsigned long uaddr, uint32_t room)
{
    if (!uaddr || !p->namelen)
        return 0;
    struct sockaddr_un_k sa;
    memset(&sa, 0, sizeof sa);
    sa.family = AF_UNIX;
    memcpy(sa.path, p->name, p->namelen);
    uint32_t full = 2 + p->namelen + (p->name[0] ? 1 : 0);
    uint32_t k = room < full ? room : full;
    if (k > sizeof sa)
        k = sizeof sa;
    copy_to_user(uaddr, &sa, k);
    return full;
}

long unix_getname(struct socket *s, uint64_t addr, uint64_t lenp, int peer)
{
    if (peer) {
        /* a peer gone already is still named, unnamed if it was, as Linux
           keeps it (Go's accept fails on a family not filled; systemd drops
           a connection whose getpeername fails: systemd-coredump's) */
        if (!s->peer && (peer == 2 || (s->peer_gone && s->type != SOCK_DGRAM)))
            return put_name(addr, lenp, s->gone_len ? s->gone_name : "", s->gone_len);
        if (!s->peer)
            return -ENOTCONN;
        return put_name(addr, lenp, s->peer->uname, s->peer->unamelen);
    }
    return put_name(addr, lenp, s->uname, s->unamelen);
}

/* ---- data ---- */

/* a blocking one returns when all is sent, or with the part that was when
   the peer goes, a signal comes or SO_SNDTIMEO passes, as Linux's (it
   stopped at a full ring before: bytes lost by programs that trust it).
   r, or 0: descriptors that go with the first byte; let go if none went */
static long stream_send(struct socket *s, const char *buf, uint64_t n, int nonblock, struct urights *r,
                        const struct unix_cred *cr)
{
    uint64_t done = 0, until = 0;
    long e = 0;
    while (done < n) {
        struct socket *p = s->peer;
        if (!p || s->shut_wr || p->shut_rd) {
            if (!done)
                sock_sigpipe();
            e = -EPIPE;
            break;
        }
        uint64_t room = URING - (p->rtail - p->rhead);
        int mark = room ? cred_mark(p, cr) : 0;
        if (mark == -ENOMEM) {
            e = mark;
            break;
        }
        if (room == 0 || mark < 0) {    /* (or too many writers' changes unread: as a full ring) */
            if (nonblock)
                break;
            if ((e = sock_wait(s, p, &until, 1)) < 0)
                break;
            continue;
        }
        if (!p->ring && !(p->ring = kmalloc(URING))) {
            e = -ENOMEM;
            break;
        }
        uint64_t k = n - done < room ? n - done : room, at = p->rtail % URING;
        uint64_t k1 = k < URING - at ? k : URING - at;
        memcpy(p->ring + at, buf + done, k1);
        memcpy(p->ring, buf + done + k1, k - k1);
        if (r) {                        /* (queued with their first byte, not before a sleep: another's may come first) */
            r->at = p->rtail;
            r->end = p->rtail + k;
            r->next = 0;
            struct urights **pp = &p->rights;
            while (*pp)
                pp = &(*pp)->next;
            *pp = r;
            r = 0;
        }
        p->rtail += k;
        done += k;
        poke(p);
    }
    urights_free(r);
    return done || !n ? (long)done : e < 0 ? e : -EAGAIN;
}

/* a read gives the descriptors sent with its first byte, and stops short
   of bytes sent with others (as Linux's does); a plain read (rp 0) drops
   those it passes */
static long stream_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek,
                        struct urights **rp, struct unix_from *fr)
{
    uint64_t until = 0;
    if (!s->connected)
        return -EINVAL;                 /* (never connected, or a listener) */
    while (s->rhead == s->rtail) {
        if (s->peer_gone || s->shut_rd || !s->peer)
            return 0;
        if (nonblock)
            return -EAGAIN;
        int w = sock_wait(s, s, &until, 0);
        if (w < 0)
            return w;
    }
    uint64_t avail = s->rtail - s->rhead;
    uint64_t k = n < avail ? n : avail;
    struct urights *r = s->rights;
    if (r && r->at == s->rhead && r->end > s->rhead && r->end - s->rhead < k)
        k = r->end - s->rhead;          /* (the read with them ends with their send) */
    if (r && r->at == s->rhead && !peek && rp) {
        s->rights = r->next;
        r->next = 0;
        *rp = r;
        r = s->rights;
    } else if (r && r->at == s->rhead) {
        r = r->next;                    /* (peeked, or dropped below) */
    }
    if (r && r->at > s->rhead && r->at - s->rhead < k)
        k = r->at - s->rhead;
    cred_pass(s);
    struct credmark *cm = s->cmarks;
    if (cm && cm->at <= s->rhead) {     /* the first byte's writer, for SCM_CREDENTIALS */
        if (fr) {
            fr->known = 1;
            fr->at_sec = fr->at_ns = 0;
            fr->pid = cm->pid;
            fr->uid = cm->uid;
            fr->gid = cm->gid;
        }
        if (s->passcred && cm->next && cm->next->at - s->rhead < k)
            k = cm->next->at - s->rhead;    /* (as Linux: one writer's bytes a read) */
    }
    if (fr) {
        fr->namelen = s->peer ? s->peer->unamelen : s->gone_len;
        memcpy(fr->name, s->peer ? s->peer->uname : s->gone_name, fr->namelen);
    }
    uint64_t at = s->rhead % URING, k1 = k < URING - at ? k : URING - at;
    memcpy(buf, s->ring + at, k1);
    memcpy(buf + k1, s->ring, k - k1);
    if (!peek) {
        s->rhead += k;
        cred_pass(s);
        while (s->rights && s->rights->at < s->rhead) {     /* passed by a plain read */
            struct urights *gone = s->rights;
            if (rp && kprintf_ratelimit())  /* (a recvmsg passing them: never meant to happen) */
                kprintf("rainyday: pid %d (%s): %d descriptors passed by a recvmsg, dropped (at %llu, head %llu)\n",
                        current->pid, current->name, gone->n, (unsigned long long)gone->at,
                        (unsigned long long)s->rhead);
            s->rights = gone->next;
            gone->next = 0;
            urights_free(gone);
        }
        poke(s);                        /* room for the writer, who sleeps on us */
    }
    return (long)k;
}

static long msg_queue(struct socket *s, struct socket *to, const char *buf, uint64_t n,
                      int nonblock, struct urights *r, const struct unix_cred *cr);

/* (r goes with the datagram, or is let go) */
static long msg_send(struct socket *s, struct socket *to, const char *buf, uint64_t n,
                     int nonblock, struct urights *r, const struct unix_cred *cr)
{
    long e = msg_queue(s, to, buf, n, nonblock, r, cr);
    if (e < 0)
        urights_free(r);
    return e;
}

static long msg_queue(struct socket *s, struct socket *to, const char *buf, uint64_t n,
                      int nonblock, struct urights *r, const struct unix_cred *cr)
{
    if (n > 65535)                      /* (d->len's most: one byte more was lost in silence) */
        return -EMSGSIZE;
    /* the datagram made first: the read of the user's bytes may sleep, and
       the destination go meanwhile (ticket 0023) */
    uint32_t nlen = s->unamelen;
    struct dgram *d = kmalloc(sizeof *d + n + nlen);
    if (!d)
        return -ENOMEM;
    memcpy(d->data + n, s->uname, nlen);
    d->namelen = (uint8_t)nlen;
    d->next = 0;
    d->src = 0;
    d->sport = 0;
    d->len = (uint16_t)n;
    d->from = s;
    d->cr_pid = cr->pid;          /* (SCM_CREDENTIALS, for a reader with SO_PASSCRED) */
    d->cr_uid = cr->uid;
    realtime_now(&d->at_sec, &d->at_ns);
    d->cr_gid = cr->gid;
    uint64_t serial0 = to ? to->serial : 0;
    int connected0 = to && to == s->peer;
    memcpy(d->data, buf, d->len);
    long e = 0;
    uint64_t until = 0;
    if (connected0)
        to = s->peer;                   /* (as it is after the copy) */
    else if (to && !(to = still_open(to, serial0)))
        e = -ECONNREFUSED;              /* (gone during the copy) */
    for (;;) {
        if (e < 0)
            break;
        if (!to) {
            if (s->type == SOCK_DGRAM && !s->peer_gone) {
                e = -ENOTCONN;
                break;
            }
            sock_sigpipe();
            e = -EPIPE;
            break;
        }
        if (s->shut_wr) {
            e = -EPIPE;
            break;
        }
        if (to->shut_rd) {
            e = s->type == SOCK_DGRAM ? -ECONNREFUSED : -EPIPE;
            break;
        }
        if (to->rq_count < UQ_MAX)
            break;
        if (nonblock) {
            e = -EAGAIN;
            break;
        }
        uint64_t serial = to->serial;
        int connected = to == s->peer;
        if ((e = sock_wait(s, to, &until, 1)) < 0)
            break;
        if (s->type != SOCK_DGRAM || connected)
            to = s->peer;               /* it may have gone while we slept */
        else if (!(to = still_open(to, serial))) {
            e = -ECONNREFUSED;          /* (sendto's: closed meanwhile, as if never there) */
            break;
        }
    }
    if (e < 0) {
        kfree(d);
        return e;
    }
    d->rights = r;
    if (to->rq_tail)
        to->rq_tail->next = d;
    else
        to->rq_head = d;
    to->rq_tail = d;
    to->rq_count++;
    poke(to);
    return (long)n;
}

/* who sent d, for recvfrom, recvmsg */
static void sent_by(const struct dgram *d, struct unix_from *fr)
{
    if (!fr)
        return;
    fr->known = 1;
    fr->pid = d->cr_pid;
    fr->uid = d->cr_uid;
    fr->gid = d->cr_gid;
    fr->at_sec = d->at_sec;
    fr->at_ns = d->at_ns;
    fr->namelen = d->namelen;
    memcpy(fr->name, d->data + d->len, d->namelen);
}

static long msg_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek,
                     struct urights **rp, struct unix_from *fr)
{
    uint64_t until = 0;
    if (!s->connected && s->type != SOCK_DGRAM)
        return -ENOTCONN;
    while (!s->rq_head) {
        if (s->shut_rd || (s->type != SOCK_DGRAM && (s->peer_gone || !s->peer)))
            return 0;
        if (nonblock)
            return -EAGAIN;
        int w = sock_wait(s, s, &until, 0);
        if (w < 0)
            return w;
    }
    struct dgram *d = s->rq_head;
    uint64_t k = n < d->len ? n : d->len;
    /* the copy to the user may sleep, and another reader take d meanwhile:
       taken off first; a peek copies it (ticket 0023) */
    long full = (peek & 0x20) ? (long)d->len : (long)k;     /* MSG_TRUNC: the message's own length */
    sent_by(d, fr);
    if (peek & 0x02) {
        char *c = kmalloc(k ? k : 1);
        if (!c)
            return -ENOMEM;
        memcpy(c, d->data, k);
        /* the descriptors too, copies (as Linux: systemd's executor peeks
           its namespace's descriptor out of a storage socket) */
        struct urights *dr = d->rights, *copy = 0;
        if (rp && dr && dr->n) {
            copy = kmalloc(sizeof *copy + (size_t)dr->n * sizeof copy->f[0]);
            if (!copy) {
                kfree(c);
                return -ENOMEM;
            }
            copy->next = 0;
            copy->at = 0;
            copy->end = 0;
            copy->n = dr->n;
            copy->charged = 0;
            copy->uid = dr->uid;
            for (int i = 0; i < dr->n; i++) {
                copy->f[i] = dr->f[i];
                if (copy->f[i])
                    copy->f[i]->refs++;
            }
        }
        memcpy(buf, c, k);
        kfree(c);
        if (rp)
            *rp = copy;
        return full;
    }
    s->rq_head = d->next;
    if (!s->rq_head)
        s->rq_tail = 0;
    s->rq_count--;
    poke(s);
    memcpy(buf, d->data, k);
    if (rp)
        *rp = d->rights;
    else
        urights_free(d->rights);
    kfree(d);
    return full;
}

/* send to the connected peer, or (datagrams) to the named socket */
long unix_send(struct socket *s, const char *buf, uint64_t n, int nonblock, uint64_t addr,
               uint64_t alen)
{
    return unix_sendmsg(s, buf, n, nonblock, addr, alen, 0, 0);
}

long unix_sendmsg(struct socket *s, const char *buf, uint64_t n, int nonblock, uint64_t addr,
                  uint64_t alen, struct urights *rights, const struct unix_cred *cr)
{
    struct unix_cred own = { current->tgid, current->uid, current->gid };
    if (!cr)
        cr = &own;
    if (is_stream(s)) {
        if (!s->connected) {
            urights_free(rights);
            return -ENOTCONN;
        }
        return stream_send(s, buf, n, nonblock, rights, cr);
    }
    struct socket *to = s->peer;
    if (addr && s->type == SOCK_DGRAM) {
        char name[UNIX_PATH + 1];
        uint32_t nlen;
        int r = get_name(addr, alen, name, &nlen);
        int err = r;
        if (r >= 0 && !(to = find_name(name, nlen, &err)))
            r = err;
        else if (r >= 0 && !name[0] && (r = landlock_scope_unix(to->ll_domain)) < 0)
            ;                           /* (outside the Landlock scope) */
        else if (r >= 0 && to->type != SOCK_DGRAM)
            r = -EPROTOTYPE;
        else if (r >= 0 && to->connected && to->peer != s)
            r = -EPERM;                 /* (Linux's unix_may_send: one connected elsewhere takes
                                           only from its peer; anyone could inject, the second audit) */
        if (r < 0) {
            urights_free(rights);
            return r;
        }
    } else if (!s->connected) {
        urights_free(rights);
        return s->type == SOCK_DGRAM ? -EDESTADDRREQ : -ENOTCONN;
    }
    return msg_send(s, to, buf, n, nonblock, rights, cr);
}

/* peek: MSG_PEEK and/or MSG_TRUNC, as dgram_recv's */
long unix_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek, struct unix_from *fr)
{
    return unix_recvmsg(s, buf, n, nonblock, peek, 0, fr);
}

long unix_recvmsg(struct socket *s, char *buf, uint64_t n, int nonblock, int peek, struct urights **rp,
                  struct unix_from *fr)
{
    if (rp)
        *rp = 0;
    if (is_stream(s))
        return stream_recv(s, buf, n, nonblock, peek & 0x02, rp, fr);
    return msg_recv(s, buf, n, nonblock, peek, rp, fr);
}

int unix_poll(struct socket *s)
{
    int ev = 0;
    if (s->peer) {
        s->peer->polled = 1;            /* (its ring is this one's room) */
        poll_key(s->peer);
    }
    if (s->listening)
        return (s->acc_head ? POLLIN : 0) | (s->shut_rd ? POLLIN | SK_RDHUP : 0) |
               (s->shut_rd && s->shut_wr ? POLLHUP : 0);
    if (is_stream(s)) {
        if (s->rhead != s->rtail)
            ev |= POLLIN;
        if (s->peer && URING - (s->peer->rtail - s->peer->rhead) > 0 && !s->shut_wr &&
            (!s->peer->passcred || s->peer->ncmarks < MAXCMARKS))
            ev |= POLLOUT;              /* (as stream_send: room in the ring, and for a writer's mark) */
    } else {
        if (s->rq_head)
            ev |= POLLIN;
        struct socket *to = s->peer;
        if (!to || to->rq_count < UQ_MAX)
            ev |= POLLOUT;
    }
    /* a hangup is both directions shut, by whichever side (one alone is
       none: dockerd takes it for a client that left) */
    int rd = s->shut_rd, wr = s->shut_wr;
    if (s->type != SOCK_DGRAM) {
        if (!s->connected)
            return ev | POLLOUT | POLLHUP | (rd ? POLLIN | SK_RDHUP : 0);
        rd |= s->peer_gone || !s->peer;
        wr |= !s->peer || s->peer->shut_rd;
    }
    if (rd)
        ev |= POLLIN | SK_RDHUP;
    if (wr)
        ev |= POLLOUT;                  /* (a write says EPIPE at once) */
    if (rd && wr)
        ev |= POLLHUP;
    return ev;
}

void unix_shutdown(struct socket *s, int how)
{
    if (how != 1)
        s->shut_rd = 1;
    if (how != 0) {
        s->shut_wr = 1;
        if (s->peer && s->type != SOCK_DGRAM)
            s->peer->peer_gone = 1;     /* the peer reads to the end, then EOF */
    }
    poke(s);
    if (s->listening)
        wakeup(&room_chan);             /* (who waits for room in its queue) */
    if (s->peer)
        poke(s->peer);
}

/* unix_diag (NETLINK_SOCK_DIAG): the socket of inode ino in the caller's
   network namespace (cookie: its SO_COOKIE, or all ones for any). Its
   type, state (TCP_LISTEN 10, _ESTABLISHED 1, _CLOSE 7), and queue: a
   listener's connections waiting and its backlog, else the bytes unread
   and those its peer has not read yet. 0, -ENOENT, -ESTALE (the cookie) */
int unix_diag_find(uint32_t ino, uint64_t cookie, struct unix_diag_info *out)
{
    for (struct socket *s = unix_socks; s; s = s->unext) {
        if ((uint32_t)s->id != ino || s->net != net_now())
            continue;
        if (cookie != ~0ull && cookie != s->id)
            return -ESTALE;
        out->type = (uint8_t)s->type;
        out->state = s->listening ? 10 : s->connected ? 1 : 7;
        out->cookie = s->id;
        if (s->listening) {
            out->rq = (uint32_t)s->nq;
            out->wq = (uint32_t)s->backlog;
        } else if (s->type == SOCK_STREAM) {
            out->rq = (uint32_t)(s->rtail - s->rhead);
            out->wq = s->peer ? (uint32_t)(s->peer->rtail - s->peer->rhead) : 0;
        } else {
            out->rq = out->wq = 0;
        }
        return 0;
    }
    return -ENOENT;
}
