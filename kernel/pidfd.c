/* Rainyday: pidfds. A descriptor that names a process (or, with PIDFD_THREAD,
   one thread) by its id: pids count up and are not reused, so the id alone
   keeps naming the same process. It polls readable once the process has
   exited, and with POLLHUP once it is reaped too. Signals go through
   pidfd_send_signal (syscall.c), waits through waitid(P_PIDFD). */
#include <stdint.h>
#include "proc.h"
#include "ns.h"
#include "fs.h"
#include "kprintf.h"
#include "ns.h"
#include "errno.h"
#include "kmalloc.h"

#define O_NONBLOCK    04000
#define O_CLOEXEC     02000000
#define PIDFD_THREAD  0200              /* O_EXCL */

struct pidfd {
    int pid;
    int thread;
};

/* is anything of it still running: the thread, or any of the process's */
static int running(struct pidfd *d)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE)
            continue;
        if (d->thread ? p->pid == d->pid : p->tgid == d->pid)
            return 1;
    }
    return 0;
}

static int reaped(struct pidfd *d)
{
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].pid == d->pid)
            return 0;
    return 1;
}

int pidfd_poll(struct file *f)
{
    struct pidfd *d = f->priv;
    if (running(d))
        return 0;
    return POLLIN | (reaped(d) ? POLLHUP : 0);
}

/* a new pidfd for pid (which exists); flags: O_NONBLOCK, PIDFD_THREAD */
long pidfd_create(int pid, int flags)
{
    struct pidfd *d = kzalloc(sizeof *d);
    if (!d)
        return -ENOMEM;
    d->pid = pid;
    d->thread = (flags & PIDFD_THREAD) != 0;
    return event_install(FILE_PIDFD, d, (flags & O_NONBLOCK) | O_CLOEXEC);
}

long sys_pidfd_open(int pid, unsigned flags)
{
    if (flags & ~(unsigned)(O_NONBLOCK | PIDFD_THREAD))
        return -EINVAL;
    if (pid <= 0)
        return -EINVAL;
    struct proc *p = proc_find_user(pid);
    if (!p || p->state == P_UNUSED)
        return -ESRCH;
    if (!(flags & PIDFD_THREAD) && p->tgid != p->pid)
        return -ENOENT;                 /* a process is named by its leader */
    return pidfd_create(p->pid, (int)flags);   /* (the global pid: pid is as the caller's namespace numbers it) */
}

/* what fd names: its pid, and whether it is one thread; -EBADF */
int pidfd_target(int fd, int *thread)
{
    struct file *f = fd_get(fd);
    if (!f || f->kind != FILE_PIDFD)
        return -EBADF;
    struct pidfd *d = f->priv;
    if (thread)
        *thread = d->thread;
    return d->pid;
}

/* /proc/<pid>/fdinfo's lines for a pidfd: the process as the reader's pid
   namespace numbers it (0: not in it), -1 once it is reaped, as Linux (a
   zombie still shows its pid: systemd's sd_event_add_child_pidfd reads it
   from here for a child that already exited, test-event's pidfd case) */
long pidfd_fdinfo(struct file *f, char *buf, size_t n)
{
    struct pidfd *d = f->priv;
    int vpid = !reaped(d) ? pid_vnr(d->pid) : -1;
    return ksnprintf(buf, n, "Pid:\t%d\nNSpid:\t%d\n", vpid, vpid);
}

/* the live thread it names, or the process's first live thread; 0: gone */
struct proc *pidfd_proc(int fd, int *thread, long *err)
{
    int t;
    int pid = pidfd_target(fd, &t);
    if (pid < 0) {
        *err = pid;
        return 0;
    }
    if (thread)
        *thread = t;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE)
            continue;
        if (t ? p->pid == pid : p->tgid == pid)
            return p;
    }
    *err = -ESRCH;
    return 0;
}
