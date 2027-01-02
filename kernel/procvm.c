/* Rainyday: who may look into another process (/proc/<pid>/mem and the like,
   process_vm_readv/writev, ptrace's attach), and process_vm_readv/writev
   themselves. Here rather than in ptrace.c, which is a unit: these are
   there with or without a debugger interface. */
#include <stdint.h>
#include "proc.h"
#include "landlock.h"
#include "cred.h"
#include "ns.h"
#include "errno.h"
#include "lib/string.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "uabi.h"

/* another thread group, with the same ids throughout, dumpable (not a
   set-id program, nor one that changed its ids since), and no capability
   the caller lacks; or CAP_SYS_PTRACE. As Linux's __ptrace_may_access and
   cap_ptrace_access_check, with the real ids. */
static int may_attach_as(struct proc *q, uint32_t uid, uint32_t gid)
{
    struct proc *me = current;
    if (q->tgid == me->tgid)
        return 0;
    if (!landlock_may_trace(q))
        return 0;                       /* (Landlock: not out of the caller's domain, capability or not) */
    if (capable(CAP_SYS_PTRACE))
        return 1;
    struct proc *l = proc_leader(q);
    if (!(q->uid == uid && q->euid == uid && q->suid == uid &&
          q->gid == gid && q->egid == gid && q->sgid == gid))
        return 0;
    for (int i = 0; i < proc_hi; i++)     /* (a process's: any of its threads may have set it) */
        if (procs[i].state != P_UNUSED && procs[i].tgid == q->tgid && (!procs[i].dumpable || procs[i].exec_gains))
            return 0;                   /* (or is in a set-id exec: do_exec) */
    /* a sandbox's member reaches its own user namespace only, as Linux's
       cap_ptrace_access_check (it has no capability in the one above) */
    if (userns_sandboxed(me) && ns_of(me, NS_USER) != ns_of(q, NS_USER))
        return 0;
    uint64_t mine = cred_real_perm(me);
    return (cred_real_perm(q) & ~mine) == 0 && (cred_real_perm(l) & ~mine) == 0;
}

/* the caller's real ids: ptrace, process_vm_*, pidfd_getfd (Linux's
   PTRACE_MODE_REALCREDS) */
int ptrace_may_attach(struct proc *q)
{
    return may_attach_as(q, current->uid, current->gid);
}

int ptrace_may_access(struct proc *q)
{
    return q == current || q->tgid == current->tgid || ptrace_may_attach(q);
}

/* the caller's filesystem ids: /proc/<pid>'s files (PTRACE_MODE_FSCREDS),
   so a server acting for a user with setfsuid looks as that user */
int ptrace_may_access_fs(struct proc *q)
{
    return q == current || q->tgid == current->tgid || may_attach_as(q, current->fsuid, current->fsgid);
}

/* process_vm_readv, process_vm_writev on iovecs copied in */
static long process_vm_iov(int pid, const uint64_t *l, uint64_t lcnt, const uint64_t *r, uint64_t rcnt,
                           int write)
{
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return -ESRCH;
    struct proc *ld = proc_leader(q);   /* (the leader, while it has the memory; gone before its threads, as a
                                           Windows main thread may: the thread named, as Linux does) */
    if (ld->state != P_ZOMBIE && ld->mm == q->mm)
        q = ld;
    if (!ptrace_may_access(q))
        return -EPERM;
    uint64_t li = 0, loff = 0, ri = 0, roff = 0;
    long total = 0;
    char buf[512];
    /* held across the copies to and from the caller (they may sleep): q
       exiting or exec'ing meanwhile ends it (ticket 0023) */
    struct mm *m = mm_hold(q);
    while (li < lcnt && ri < rcnt) {
        uint64_t lleft = l[li * 2 + 1] - loff, rleft = r[ri * 2 + 1] - roff;
        if (!lleft) {
            li++;
            loff = 0;
            continue;
        }
        if (!rleft) {
            ri++;
            roff = 0;
            continue;
        }
        uint64_t n = lleft < rleft ? lleft : rleft;
        if (n > sizeof buf)
            n = sizeof buf;
        uint64_t la = l[li * 2] + loff, ra = r[ri * 2] + roff;
        long got;
        if (write) {
            got = copy_from_user(buf, la, n) ? -EFAULT : uvm_access(q, m, ra, buf, n, 1, 0);
        } else {
            got = uvm_access(q, m, ra, buf, n, 0, 0);
            if (got > 0 && copy_to_user(la, buf, (uint64_t)got))
                got = -EFAULT;
        }
        if (got <= 0) {
            total = total ? total : -EFAULT;
            break;
        }
        total += got;
        loff += (uint64_t)got;
        roff += (uint64_t)got;
        if ((uint64_t)got < n)
            break;
    }
    mm_drop(m);
    return total;
}

/* process_vm_readv, process_vm_writev: between this process's iovecs and
   another's, as a debugger may */
long sys_process_vm(int pid, unsigned long liov, uint64_t lcnt, unsigned long riov, uint64_t rcnt,
                    uint64_t flags, int write)
{
    if (flags)
        return -EINVAL;
    if (lcnt > 1024 || rcnt > 1024)
        return -EINVAL;
    /* both iovec arrays copied in first, before q is looked up (a copy
       may sleep) */
    uint64_t *l = kmalloc((lcnt + rcnt) * 16 + 16);
    if (!l)
        return -ENOMEM;
    uint64_t *r = l + lcnt * 2;
    if (copy_from_user(l, liov, lcnt * IOVEC_SIZE) || copy_from_user(r, riov, rcnt * IOVEC_SIZE)) {
        kfree(l);
        return -EFAULT;
    }
    IOVECS_WIDEN(l, lcnt);
    IOVECS_WIDEN(r, rcnt);
    /* a length negative as a ssize_t: EINVAL, before anything is copied
       (two of ~0 copied on, past both buffers, until a page was missing) */
    uint64_t top = UWORD == 4 ? 0x7FFFFFFFull : 0x7FFFFFFFFFFFFFFFull;
    for (uint64_t i = 0; i < lcnt + rcnt; i++)
        if (l[i * 2 + 1] > top) {
            kfree(l);
            return -EINVAL;
        }
    long total = process_vm_iov(pid, l, lcnt, r, rcnt, write);
    kfree(l);
    return total;
}
