/* Rainyday: network block devices, /dev/nbd0 .. nbd3 (Linux's interface,
   <linux/nbd.h>): a disk whose sectors a process serves over a socket, so
   a disk driver can live in user space (drivers/umass) and a remote disk
   can be one. The server hands over one end of an AF_UNIX stream
   (NBD_SET_SOCK), sets the size, and calls NBD_DO_IT, which keeps the
   disk until NBD_DISCONNECT, the server's end closing, or a signal to
   that thread. Each transfer is one request and its reply, one at a time
   (the wire allows more in flight; nothing here needs them).

   The socket is read and written without blocking, sleeping for its
   wakeups, so a signal to a process reading the disk cannot cut a request
   in half (sleep_on would give up on it); a broken stream ends the disk. */
#include <stdint.h>
#include "blk.h"
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../net/socket.h"
#include "../cred.h"

#define NNBD      4
#define NBD_MAJOR 43
#define NBD_MINORS 32                   /* per device, as Linux numbers them: nbd1 is 43:32 */

#define NBD_MAX_SECT 2048               /* 1 MiB a request: one round trip to the server, which splits
                                           it as its device wants (usb storage: 120 KiB commands) */
#define NBD_SET_SOCK        0xab00
#define NBD_SET_BLKSIZE     0xab01
#define NBD_SET_SIZE        0xab02
#define NBD_DO_IT           0xab03
#define NBD_CLEAR_SOCK      0xab04
#define NBD_CLEAR_QUE       0xab05
#define NBD_PRINT_DEBUG     0xab06
#define NBD_SET_SIZE_BLOCKS 0xab07
#define NBD_DISCONNECT      0xab08
#define NBD_SET_TIMEOUT     0xab09
#define NBD_SET_FLAGS       0xab0a

#define NBD_FLAG_READ_ONLY  (1 << 1)
#define NBD_FLAG_SEND_FLUSH (1 << 2)
#define NBD_CMD_READ  0
#define NBD_CMD_WRITE 1
#define NBD_CMD_DISC  2
#define NBD_CMD_FLUSH 3
#define NBD_REQUEST_MAGIC 0x25609513u
#define NBD_REPLY_MAGIC   0x67446698u

struct nbd {
    struct blkdev *d;
    struct file *f;                     /* the socket; 0: none */
    uint64_t bytes;                     /* the size set */
    uint32_t bsize, flags, timeout;
    int serving;                        /* a thread is in NBD_DO_IT */
    int dead;                           /* disconnected, or the stream broke */
    int busy;                           /* a request is on the wire */
    uint64_t handle;
};

static struct nbd nbds[NNBD];

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (24 - 8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* all n bytes, or -1 (the stream broke) */
static int send_all(struct socket *s, const void *buf, uint64_t n)
{
    const char *b = buf;
    while (n) {
        long r = sock_write(s, b, n, 1);
        if (r == -EAGAIN) {
            if (!s->peer)
                return -1;
            sleep_nointr(s->peer);      /* (a writer waits on the reader's buffer) */
            continue;
        }
        if (r <= 0)
            return -1;
        b += r;
        n -= (uint64_t)r;
    }
    return 0;
}

static int recv_all(struct socket *s, void *buf, uint64_t n)
{
    char *b = buf;
    while (n) {
        long r = sock_read(s, b, n, 1);
        if (r == -EAGAIN) {
            sleep_nointr(s);
            continue;
        }
        if (r <= 0)
            return -1;
        b += r;
        n -= (uint64_t)r;
    }
    return 0;
}

/* a request, and for a read its data; the reply's error, or -1 */
static int transact(struct nbd *n, uint32_t type, uint64_t from, void *buf, uint32_t len)
{
    struct socket *s = n->f->sock;
    uint8_t req[28], rep[16];
    uint64_t h = ++n->handle;
    put32(req, NBD_REQUEST_MAGIC);
    put32(req + 4, type);
    memcpy(req + 8, &h, 8);
    put32(req + 16, (uint32_t)(from >> 32));
    put32(req + 20, (uint32_t)from);
    put32(req + 24, len);
    if (send_all(s, req, sizeof req) < 0 || (type == NBD_CMD_WRITE && send_all(s, buf, len) < 0))
        return -1;
    if (type == NBD_CMD_DISC)
        return 0;
    if (recv_all(s, rep, sizeof rep) < 0 || get32(rep) != NBD_REPLY_MAGIC || memcmp(rep + 8, &h, 8) != 0)
        return -1;
    uint32_t err = get32(rep + 4);
    if (!err && type == NBD_CMD_READ && recv_all(s, buf, len) < 0)
        return -1;
    return (int)err;
}

static void broke(struct nbd *n)
{
    if (!n->dead)
        kprintf("rainyday: %s: its server is gone\n", n->d->name);
    n->dead = 1;
    wakeup(&n->serving);
}

/* one request, when the ones before it are answered: 0, the server's error, or -1 (it is gone) */
static int ask(struct nbd *n, uint32_t type, uint64_t from, void *buf, uint32_t len)
{
    while (n->busy)
        sleep_nointr(&n->busy);
    if (!n->f || n->dead)
        return -1;
    n->busy = 1;
    int r = transact(n, type, from, buf, len);
    if (r < 0)
        broke(n);
    n->busy = 0;
    wakeup(&n->busy);
    return r;
}

/* what the server's device holds in its cache, to its medium (fsync, sync, power off) */
static int nbd_flush(struct blkdev *d)
{
    int r = ask(d->priv, NBD_CMD_FLUSH, 0, 0, 0);
    if (r && kprintf_ratelimit())
        kprintf("rainyday: %s: a flush failed (%d)\n", d->name, r);
    return r ? -EIO : 0;
}

static int nbd_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    int r = ask(d->priv, write ? NBD_CMD_WRITE : NBD_CMD_READ, sector * 512, buf, nsect * 512);
    if (r && kprintf_ratelimit())      /* (the server's answer, or the socket gone: said, as a disk's error is) */
        kprintf("rainyday: %s: %s of %u sectors at %llu failed (%d)\n", d->name, write ? "a write" : "a read",
                nsect, (unsigned long long)sector, r);
    return r ? -EIO : 0;
}

void nbd_init(void)
{
    for (int i = 0; i < NNBD; i++) {
        char name[8];
        ksnprintf(name, sizeof name, "nbd%d", i);
        nbds[i].d = blk_add(name, DEV(NBD_MAJOR, i * NBD_MINORS), 0, 0, nbd_rw, &nbds[i]);
        if (nbds[i].d)
            nbds[i].d->max_sectors = NBD_MAX_SECT;
        nbds[i].bsize = 1024;
    }
}

static void clear_sock(struct nbd *n)
{
    if (n->f)
        file_close(n->f);
    n->f = 0;
}

/* serve until it is over; then the disk is empty again */
static long do_it(struct nbd *n)
{
    struct blkdev *d = n->d;
    if (!n->f)
        return -EINVAL;
    if (n->serving)
        return -EBUSY;
    n->serving = 1;
    n->dead = 0;
    d->sectors = n->bytes / 512;
    d->readonly = (n->flags & NBD_FLAG_READ_ONLY) != 0;
    d->flush = n->flags & NBD_FLAG_SEND_FLUSH ? nbd_flush : 0;      /* (a server that did not say so is not asked) */
    d->unflushed = 0;
    blk_rescan(d);                      /* its partitions (nbd0p1, ...) */
    while (!n->dead)
        if (sleep_on(&n->serving) < 0)
            break;                      /* (a signal: the server is going) */
    n->dead = 1;
    while (n->busy)
        sleep_nointr(&n->busy);
    bcache_forget(d, 0, d->sectors);
    d->flush = 0;
    d->sectors = 0;
    blk_rescan(d);                      /* (no sectors: its partitions go) */
    d->bsize = 0;
    clear_sock(n);
    n->flags = 0;                       /* (the next server says its own) */
    n->serving = 0;
    return 0;
}

/* an nbd's own ioctls; -ENOTTY for the others */
long nbd_ioctl(struct blkdev *d, uint64_t req, unsigned long arg)
{
    if (!d || (d->rdev >> 8) != NBD_MAJOR || d->partno)
        return -ENOTTY;
    struct nbd *n = d->priv;
    if ((req >> 8) != 0xab)
        return -ENOTTY;                 /* (the block ioctls: blkdev.c's) */
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;                  /* (as on Linux: each of its own) */
    switch (req) {
    case NBD_SET_SOCK: {
        if (n->f)
            return -EBUSY;
        struct file *f = fd_get((long)arg);
        if (!f)
            return -EBADF;
        if (f->kind != FILE_SOCKET || f->sock->domain != AF_UNIX || !f->sock->connected)
            return -EINVAL;             /* (an AF_UNIX stream: TCP servers not yet) */
        f->refs++;
        n->f = f;
        return 0;
    }
    case NBD_SET_BLKSIZE:
        if (arg < 512 || arg > 4096 || (arg & (arg - 1)))
            return -EINVAL;
        n->bytes = n->bytes / n->bsize * arg;
        n->bsize = (uint32_t)arg;
        return 0;
    case NBD_SET_SIZE:
        n->bytes = arg / n->bsize * n->bsize;
        return 0;
    case NBD_SET_SIZE_BLOCKS:
        n->bytes = (uint64_t)arg * n->bsize;
        return 0;
    case NBD_SET_TIMEOUT:
        n->timeout = (uint32_t)arg;
        return 0;
    case NBD_SET_FLAGS:
        n->flags = (uint32_t)arg;
        return 0;
    case NBD_DO_IT:
        return do_it(n);
    case NBD_CLEAR_SOCK:
        if (n->serving) {               /* (NBD_DO_IT lets go of it) */
            n->dead = 1;
            wakeup(&n->serving);
            return 0;
        }
        clear_sock(n);
        return 0;
    case NBD_CLEAR_QUE:
    case NBD_PRINT_DEBUG:
        return 0;
    case NBD_DISCONNECT:
        if (!n->f)
            return -EINVAL;
        if (n->serving && !n->dead) {
            bsync_dev(d);
            while (n->busy)
                sleep_nointr(&n->busy);
            /* (the waits slept: the server may have gone, its socket been
               cleared, meanwhile; ticket 0023) */
            if (n->f && n->serving && !n->dead) {
                n->busy = 1;
                transact(n, NBD_CMD_DISC, 0, 0, 0);
                n->busy = 0;
                wakeup(&n->busy);
            }
        }
        n->dead = 1;
        wakeup(&n->serving);
        return 0;
    }
    return -ENOTTY;
}
