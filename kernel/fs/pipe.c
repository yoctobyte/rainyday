/* Gibux: pipes. A ring buffer with a count of open read and write ends;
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
};

int poll_chan;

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

void pipe_close(struct pipe *pp, int write_end)
{
    if (write_end)
        pp->writers--;
    else
        pp->readers--;
    wakeup(pp);
    wakeup(&poll_chan);
    if (pp->readers == 0 && pp->writers == 0)
        kfree(pp);
}

int pipe_poll(struct pipe *pp, int write_end)
{
    int ev = 0;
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
