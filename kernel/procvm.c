/* Rainyday: who may look into another process (/proc/<pid>/mem and the like,
   process_vm_readv/writev, ptrace's attach), and process_vm_readv/writev
   themselves. Here rather than in ptrace.c, which is a unit: these are
   there with or without a debugger interface. */
#include <stdint.h>
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "lib/string.h"

/* another thread group, with the same ids throughout, or the capability */
int ptrace_may_attach(struct proc *q)
{
    struct proc *me = current;
    if (q->tgid == me->tgid)
        return 0;
    if (capable(CAP_SYS_PTRACE))
        return 1;
    return q->uid == me->uid && q->euid == me->uid && q->suid == me->uid &&
           q->gid == me->gid && q->egid == me->gid && q->sgid == me->gid;
}

int ptrace_may_access(struct proc *q)
{
    return q == current || q->tgid == current->tgid || ptrace_may_attach(q);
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
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return -ESRCH;
    q = proc_leader(q);
    if (!ptrace_may_access(q))
        return -EPERM;
    if (!uvm_range_ok(current, liov, lcnt * 16) || !uvm_range_ok(current, riov, rcnt * 16))
        return -EFAULT;
    const uint64_t *l = (const uint64_t *)liov, *r = (const uint64_t *)riov;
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
        if (!uvm_range_ok(current, la, n)) {
            total = total ? total : -EFAULT;
            break;
        }
        long got;
        if (write) {
            memcpy(buf, (const void *)(unsigned long)la, n);
            got = uvm_access(q, m, ra, buf, n, 1, 0);
        } else {
            got = uvm_access(q, m, ra, buf, n, 0, 0);
            if (got > 0)
                memcpy((void *)(unsigned long)la, buf, (uint64_t)got);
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
