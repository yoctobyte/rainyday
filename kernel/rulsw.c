/* Rainyday: RULSW, the kernel side of NT processes (ticket 0083; the
   messages: include/uapi/rainyday/rulsw.h). An NT process's system call
   is not served here: it becomes a request to NNT, the one userland
   server holding /dev/rulsw, and the calling thread waits for the reply.
   NNT answers with the NT status, or asks the thread to run one Linux
   call in its own context (delegation: the data stays in the client);
   the result goes back as a new request with the same tag.

   Each waiting thread's request lives on its own kernel stack (it
   sleeps there): a queue of them not yet read, a list of those NNT has
   read and not answered. NNT gone: every waiter gets
   STATUS_UNSUCCESSFUL, and new calls too until another one opens. A
   thread killed while it waits leaves; NNT is told (RULSW_GONE). */
#include <stdint.h>
#include <rainyday/rulsw.h>             /* (include/uapi: shared with NNT) */
#include "rulsw.h"
#include "fs.h"
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "asm/trap.h"

#define STATUS_UNSUCCESSFUL 0xC0000001u

struct waiter {
    struct waiter *next;
    struct rulsw_req req;
    struct rulsw_rep rep;
    int answered;
    int heap;                           /* a GONE notice: kmalloc'd, freed when read */
};

static int server_open;
static struct waiter *queue, **qtail = &queue;   /* not yet read by NNT */
static struct waiter *taken;                      /* read, not yet answered */
static uint64_t seq;

static void enqueue(struct waiter *w)
{
    w->next = 0;
    *qtail = w;
    qtail = &w->next;
    wakeup(&queue);
    wakeup(&poll_chan);
}

static int unlink_from(struct waiter **head, struct waiter *w)
{
    for (struct waiter **pp = head; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            return 1;
        }
    return 0;
}

static void unqueue(struct waiter *w)
{
    unlink_from(&queue, w);
    qtail = &queue;
    while (*qtail)
        qtail = &(*qtail)->next;
}

/* calls a delegated Linux call may not be: they leave or replace the
   thread's frame (its NT call would never be answered) */
static int not_delegable(uint64_t nr)
{
    return nr == 15 || nr == 56 || nr == 57 || nr == 58 || nr == 59 || nr == 322 || nr == 435;
}

long rulsw_syscall(struct trapframe *tf)
{
    struct proc *me = current;
    if (!server_open)
        return STATUS_UNSUCCESSFUL;
    struct waiter w;
    memset(&w, 0, sizeof w);
    w.req.magic = RULSW_MAGIC;
    w.req.kind = RULSW_CALL;
    w.req.tag = (uint64_t)(uint32_t)me->pid << 32 | (uint32_t)++seq;
    w.req.pid = me->tgid;
    w.req.tid = me->pid;
    w.req.nr = tf->rax;
    w.req.arg[0] = tf->r10;
    w.req.arg[1] = tf->rdx;
    w.req.arg[2] = tf->r8;
    w.req.arg[3] = tf->r9;
    w.req.rsp = tf->rsp;
    w.req.rip = tf->rip;
    for (;;) {
        w.answered = 0;
        enqueue(&w);
        while (!w.answered) {
            sleep_nointr(&w);
            if (!w.answered && syscall_break() == 2) {
                /* killed: out of the queue, or NNT is told */
                if (!unlink_from(&taken, &w)) {
                    unqueue(&w);
                } else if (server_open) {
                    struct waiter *g = kzalloc(sizeof *g);
                    if (g) {
                        g->req = w.req;
                        g->req.kind = RULSW_GONE;
                        g->heap = 1;
                        enqueue(g);
                    }
                }
                return -EINTR;
            }
        }
        if (w.rep.kind != RULSW_LINUX)
            return (long)(uint32_t)w.rep.status;    /* (an NTSTATUS: 32 bits) */
        uint64_t *a = w.rep.a;
        long r = not_delegable(w.rep.nr) ? -EPERM
               : syscall_run(tf, w.rep.nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        if (!server_open)
            return STATUS_UNSUCCESSFUL;
        w.req.kind = RULSW_RESULT;
        w.req.result = r;
    }
}

long rulsw_enter(void)
{
    if (!server_open)
        return -ENXIO;                  /* (no NNT: nobody would answer) */
    current->rulsw = 1;
    return 0;
}

/* ---- NNT's side: /dev/rulsw ---- */

int rulsw_open(struct file **out, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (server_open)
        return -EBUSY;                  /* (one NNT) */
    struct file *f = file_new(FILE_RULSW, flags);
    if (!f)
        return -ENOMEM;
    server_open = 1;
    *out = f;
    return 0;
}

static void fail(struct waiter *w)
{
    if (w->heap) {
        kfree(w);
        return;
    }
    w->rep.kind = RULSW_DONE;
    w->rep.status = STATUS_UNSUCCESSFUL;
    w->answered = 1;
    wakeup(w);
}

void rulsw_close(struct file *f)
{
    (void)f;
    server_open = 0;
    while (queue) {
        struct waiter *w = queue;
        queue = w->next;
        fail(w);
    }
    qtail = &queue;
    while (taken) {
        struct waiter *w = taken;
        taken = w->next;
        fail(w);
    }
}

int rulsw_poll(struct file *f)
{
    (void)f;
    return (queue ? POLLIN : 0) | POLLOUT;
}

long rulsw_read(struct file *f, void *buf, uint64_t n)
{
    if (n < sizeof(struct rulsw_req))
        return -EINVAL;
    while (!queue) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(&queue) < 0)
            return -EINTR;
    }
    struct waiter *w = queue;
    unqueue(w);
    memcpy(buf, &w->req, sizeof w->req);
    if (w->heap) {
        kfree(w);
    } else {
        w->next = taken;
        taken = w;
    }
    return (long)sizeof w->req;
}

long rulsw_write(struct file *f, const void *buf, uint64_t n)
{
    (void)f;
    struct rulsw_rep rep;
    if (n != sizeof rep)
        return -EINVAL;
    memcpy(&rep, buf, sizeof rep);
    if (rep.magic != RULSW_MAGIC || (rep.kind != RULSW_DONE && rep.kind != RULSW_LINUX))
        return -EINVAL;
    for (struct waiter *w = taken; w; w = w->next)
        if (w->req.tag == rep.tag) {
            unlink_from(&taken, w);
            w->rep = rep;
            w->answered = 1;
            wakeup(w);
            return (long)n;
        }
    return -ENOENT;                     /* (that thread went: RULSW_GONE is on its way) */
}

void rulsw_make_node(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "rulsw", S_IFCHR | 0600, DEV_RULSW);
}
