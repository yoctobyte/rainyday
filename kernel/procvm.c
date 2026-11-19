/* Rainyday: who may look into another process (/proc/<pid>/mem and the like,
   process_vm_readv/writev, ptrace's attach), and process_vm_readv/writev
   themselves. Here rather than in ptrace.c, which is a unit: these are
   there with or without a debugger interface. */
#include <stdint.h>
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "lib/string.h"
#include "kmalloc.h"
#include "uaccess.h"

/* another thread group, with the same ids throughout, dumpable (not a
   set-id program, nor one that changed its ids since), and no capability
   the caller lacks; or CAP_SYS_PTRACE. As Linux's __ptrace_may_access and
   cap_ptrace_access_check, with the real ids. */
int ptrace_may_attach(struct proc *q)
{
    struct proc *me = current;
    if (q->tgid == me->tgid)
        return 0;
    if (capable(CAP_SYS_PTRACE))
        return 1;
    struct proc *l = proc_leader(q);
    if (!(q->uid == me->uid && q->euid == me->uid && q->suid == me->uid &&
          q->gid == me->gid && q->egid == me->gid && q->sgid == me->gid))
        return 0;
    for (int i = 0; i < NPROC; i++)     /* (a process's: any of its threads may have set it) */
        if (procs[i].state != P_UNUSED && procs[i].tgid == q->tgid && !procs[i].dumpable)
            return 0;
    return (q->cap_perm & ~me->cap_perm) == 0 && (l->cap_perm & ~me->cap_perm) == 0;
}

int ptrace_may_access(struct proc *q)
{
    return q == current || q->tgid == current->tgid || ptrace_may_attach(q);
}

/* process_vm_readv, process_vm_writev on iovecs copied in */
static long process_vm_iov(int pid, const uint64_t *l, uint64_t lcnt, const uint64_t *r, uint64_t rcnt,
                           int write)
{
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return -ESRCH;
    q = proc_leader(q);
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
    if (copy_from_user(l, liov, lcnt * 16) || copy_from_user(r, riov, rcnt * 16)) {
        kfree(l);
        return -EFAULT;
    }
    long total = process_vm_iov(pid, l, lcnt, r, rcnt, write);
    kfree(l);
    return total;
}
