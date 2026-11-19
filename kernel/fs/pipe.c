/* Rainyday: pipes. A ring buffer with a count of open read and write ends;
   readers and writers sleep on the pipe. */
#include "../fs.h"
#include "../proc.h"
#include "../kmalloc.h"
#include "../errno.h"

#define PIPE_SIZE 16384

struct pipe {
    char buf[PIPE_SIZE];
    uint64_t r, w;              /* total bytes read and written; w - r is the fill */
    int readers, writers;
    struct inode *ip;           /* a named pipe's inode */
    uint64_t ropens, wopens;    /* opens so far, for a FIFO open waiting on the other side */
    uint64_t id;                /* its name in /proc (pipe:[id]) and fstat's st_ino */
};

int poll_chan;

/* a number for a pipe or socket, as Linux's pipefs and sockfs inode
   numbers: what /proc shows of it instead of a kernel address */
uint64_t anon_ino_next(void)
{
    static uint64_t next = 1000;
    return ++next;
}

uint64_t pipe_id(struct pipe *pp)
{
    return pp->id;
}

int pipe_create(struct file **rd, struct file **wr)
{
    struct pipe *pp = kzalloc(sizeof *pp);
    struct file *a = kzalloc(sizeof *a);
    struct file *b = kzalloc(sizeof *b);
    if (!pp || !a || !b) {
        kfree(pp);
        kfree(a);
        kfree(b);
        return -ENOMEM;
    }
    pp->readers = pp->writers = 1;
    pp->id = anon_ino_next();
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

long pipe_read(struct pipe *pp, char *buf, uint64_t n, int nonblock)
{
    while (pp->w == pp->r) {
        if (pp->writers == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(pp) < 0)
            return -EINTR;
    }
    uint64_t done = 0;
    while (done < n && pp->r < pp->w) {
        buf[done++] = pp->buf[pp->r % PIPE_SIZE];
        pp->r++;
    }
    wakeup(pp);
    wakeup(&poll_chan);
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
        if (pp->w - pp->r == PIPE_SIZE) {
            if (nonblock)
                return done ? (long)done : -EAGAIN;
            wakeup(pp);
            if (sleep_on(pp) < 0)
                return done ? (long)done : -EINTR;
            continue;
        }
        while (done < n && pp->w - pp->r < PIPE_SIZE) {
            pp->buf[pp->w % PIPE_SIZE] = buf[done++];
            pp->w++;
        }
    }
    wakeup(pp);
    wakeup(&poll_chan);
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
        if (sleep_on(pp) < 0)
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
        if (pp->w - pp->r < PIPE_SIZE)
            return (long)(PIPE_SIZE - (pp->w - pp->r));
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
    uint64_t k = 0;
    for (; k < n && pp->r + k < pp->w; k++)
        buf[k] = pp->buf[(pp->r + k) % PIPE_SIZE];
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
        for (uint64_t k = 0; k < n; k++)
            out->buf[(out->w + k) % PIPE_SIZE] = in->buf[(in->r + k) % PIPE_SIZE];
        out->w += n;
        wakeup(out);
        wakeup(&poll_chan);
        return (long)n;
    }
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
    if (pp->readers == 0 && pp->writers == 0) {
        if (pp->ip)
            pp->ip->fifo = 0;           /* unread data goes with the last close */
        kfree(pp);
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
        pp = kzalloc(sizeof *pp);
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
            kfree(pp);
        }
        *err = -ENXIO;
        return 0;
    }
    struct file *f = kzalloc(sizeof *f);
    if (!f) {
        if (pp->readers == 0 && pp->writers == 0) {
            ip->fifo = 0;
            kfree(pp);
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
    wakeup(pp);
    wakeup(&poll_chan);
    if (acc == 2 || nonblock)
        return f;
    /* wait for the other side to have opened */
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

int pipe_poll(struct pipe *pp, int write_end)
{
    int ev = 0;
    if (write_end == 2) {               /* a FIFO open both ways */
        if (pp->w != pp->r)
            ev |= POLLIN;
        if (pp->w - pp->r < PIPE_SIZE)
            ev |= POLLOUT;
        return ev;
    }
    if (write_end) {
        if (pp->readers == 0)
            ev |= POLLERR;
        else if (pp->w - pp->r < PIPE_SIZE)
            ev |= POLLOUT;
    } else {
        if (pp->w != pp->r)
            ev |= POLLIN;
        if (pp->writers == 0)
            ev |= POLLHUP;
    }
    return ev;
}
