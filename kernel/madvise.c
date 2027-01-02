/* Rainyday: madvise, process_madvise, process_mrelease, mseal.
 *
 * Nothing is ever paged out and there are no huge pages, so most advice
 * is only checked: the access pattern, WILLNEED, COLD, PAGEOUT, KSM's and
 * transparent huge pages'. What it changes: DONTNEED and FREE drop a
 * private region's pages (the next touch brings zeros, or the file's page
 * again); DONTFORK, WIPEONFORK and DONTDUMP mark regions (and DOFORK,
 * KEEPONFORK, DODUMP clear them); POPULATE_READ and POPULATE_WRITE fault
 * pages in. mseal marks regions that may then not be unmapped, moved,
 * reprotected, or (read-only private ones) emptied by madvise.
 */
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "cred.h"
#include "errno.h"
#include "fs.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "uabi.h"

#define MADV_NORMAL          0
#define MADV_RANDOM          1
#define MADV_SEQUENTIAL      2
#define MADV_WILLNEED        3
#define MADV_DONTNEED        4
#define MADV_FREE            8
#define MADV_REMOVE          9
#define MADV_DONTFORK       10
#define MADV_DOFORK         11
#define MADV_MERGEABLE      12
#define MADV_UNMERGEABLE    13
#define MADV_HUGEPAGE       14
#define MADV_NOHUGEPAGE     15
#define MADV_DONTDUMP       16
#define MADV_DODUMP         17
#define MADV_WIPEONFORK     18
#define MADV_KEEPONFORK     19
#define MADV_COLD           20
#define MADV_PAGEOUT        21
#define MADV_POPULATE_READ  22
#define MADV_POPULATE_WRITE 23
#define MADV_DONTNEED_LOCKED 24
#define MADV_COLLAPSE       25

#define UIO_MAXIOV 1024

/* (MERGEABLE, UNMERGEABLE: EINVAL, as a Linux without KSM: none here) */
static int known(int advice)
{
    if (advice == MADV_MERGEABLE || advice == MADV_UNMERGEABLE)
        return 0;
    return (advice >= MADV_NORMAL && advice <= MADV_DONTNEED) ||
           (advice >= MADV_FREE && advice <= MADV_COLLAPSE);
}

/* advice that throws memory away (which a seal forbids on read-only
   private anonymous memory) */
static int discards(int advice)
{
    return advice == MADV_DONTNEED || advice == MADV_DONTNEED_LOCKED || advice == MADV_FREE ||
           advice == MADV_REMOVE || advice == MADV_DONTFORK || advice == MADV_WIPEONFORK;
}

/* advice that marks the regions themselves */
static int marks(int advice)
{
    return advice == MADV_DONTFORK || advice == MADV_DOFORK || advice == MADV_WIPEONFORK ||
           advice == MADV_KEEPONFORK || advice == MADV_DONTDUMP || advice == MADV_DODUMP ||
           advice == MADV_HUGEPAGE || advice == MADV_NOHUGEPAGE;
}

static int anon_private(struct vma *v)
{
    return !v->ip && !v->shared;
}

/* the region holding va, or else the lowest one above it; 0: none */
static struct vma *at_or_after(struct proc *p, uint64_t va)
{
    struct vma *best = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next) {
        if (v->start == v->end || v->end <= va)
            continue;
        if (v->start <= va)
            return v;
        if (!best || v->start < best->start)
            best = v;
    }
    return best;
}

/* every page of [lo, hi) in some region */
static int covered(struct proc *p, uint64_t lo, uint64_t hi)
{
    while (lo < hi) {
        struct vma *v = at_or_after(p, lo);
        if (!v || v->start > lo)
            return 0;
        lo = v->end;
    }
    return 1;
}

/* the private pages of [lo, hi) go */
static void discard(struct proc *p, uint64_t lo, uint64_t hi)
{
    uvm_discard(p, lo, hi);
}

/* one region's part, [lo, hi), of the advice */
static long advise_region(struct proc *p, struct vma *v, uint64_t lo, uint64_t hi, int advice)
{
    if ((v->flags & VMA_LOCKED) && (advice == MADV_DONTNEED || advice == MADV_FREE || advice == MADV_REMOVE))
        return -EINVAL;                 /* (mlock's pages stay, but for MADV_DONTNEED_LOCKED) */
    switch (advice) {
    case MADV_DONTNEED:
    case MADV_DONTNEED_LOCKED:
        if (!v->shared)                 /* shared pages are kept by their file */
            discard(p, lo, hi);
        return 0;
    case MADV_FREE:
        if (!anon_private(v))
            return -EINVAL;
        discard(p, lo, hi);
        return 0;
    case MADV_REMOVE: {
        /* a hole punched in the file under a shared writable mapping; its
           pages here go, and fault in again as zeros (another process that
           maps them keeps the pages it has) */
        if (!v->ip)
            return -EINVAL;
        if (!v->shared || !(v->prot & PROT_WRITE))
            return -EACCES;
        int r = fs_punch(v->ip, v->off + (lo - v->start), hi - lo, 0);
        if (r < 0)
            return r;
        discard(p, lo, hi);
        return 0;
    }
    case MADV_WIPEONFORK:
        if (!anon_private(v))
            return -EINVAL;
        v->flags |= VMA_WIPEONFORK;
        return 0;
    case MADV_KEEPONFORK:
        v->flags &= ~VMA_WIPEONFORK;
        return 0;
    case MADV_DONTFORK:
        v->flags |= VMA_DONTFORK;
        return 0;
    case MADV_DOFORK:
        v->flags &= ~VMA_DONTFORK;
        return 0;
    case MADV_DONTDUMP:
        v->flags |= VMA_DONTDUMP;
        return 0;
    case MADV_HUGEPAGE:                 /* (huge pages: anonymous private memory; ticket 0107) */
        v->flags = (v->flags | VMA_HUGE) & ~VMA_NOHUGE;
        return 0;
    case MADV_NOHUGEPAGE:
        v->flags = (v->flags | VMA_NOHUGE) & ~VMA_HUGE;
        return 0;
    case MADV_DODUMP:
        v->flags &= ~VMA_DONTDUMP;
        return 0;
    case MADV_POPULATE_READ:
    case MADV_POPULATE_WRITE: {
        int write = advice == MADV_POPULATE_WRITE;
        if (v->prot == 0 || (write && !(v->prot & PROT_WRITE)))
            return -EINVAL;
        for (uint64_t va = lo; va < hi; va += PAGE_SIZE) {
            int r = uvm_fault_wait(p, va, write);
            if (r < 0)
                return r == -ENOMEM ? -ENOMEM : -EFAULT;   /* (Linux's: out of memory, ENOMEM) */
        }
        return 0;
    }
    }
    return 0;                           /* only a hint */
}

/* madvise on p's memory (current's, unless the advice changes nothing) */
static long advise(struct proc *p, uint64_t start, uint64_t len, int advice)
{
    if (start & (PAGE_SIZE - 1))
        return -EINVAL;
    if (!known(advice))
        return -EINVAL;
    uint64_t rlen = PAGE_ROUND_UP(len);
    if (rlen < len || start + rlen < start || (UWORD == 4 && (start + rlen) >> 32))
        return -EINVAL;
    uint64_t end = start + rlen;
    if (end == start)
        return 0;
    if (discards(advice))
        for (struct vma *v = p->mm->vmas; v; v = v->next)
            if ((v->flags & VMA_SEALED) && v->start < end && v->end > start &&
                anon_private(v) && !(v->prot & PROT_WRITE))
                return -EPERM;
    if (marks(advice) && uvm_split(p, start, end) < 0)
        return -EAGAIN;
    long r = 0;
    uint64_t va = start;
    while (va < end) {
        struct vma *v = at_or_after(p, va);
        if (!v || v->start >= end) {
            r = -ENOMEM;                /* a hole at the end */
            break;
        }
        if (v->start > va)
            r = -ENOMEM;                /* a hole: still advised past it */
        uint64_t lo = v->start > va ? v->start : va;
        uint64_t hi = v->end < end ? v->end : end;
        long e = advise_region(p, v, lo, hi, advice);
        if (e < 0)
            return e;
        va = hi;
    }
    return r;
}

long sys_madvise(uint64_t start, uint64_t len, int advice)
{
    return advise(current, start, len, advice);
}

/* process_madvise: advice for the ranges iov[0..n) of the process a pidfd
   names; to another process, only what changes nothing (and the right to
   read its memory and CAP_SYS_NICE). The bytes advised. */
long sys_process_madvise(int pidfd, unsigned long uiov, uint64_t n, int advice, unsigned flags)
{
    if (flags || n > UIO_MAXIOV)
        return -EINVAL;
    /* the ranges in first, before the process is looked up */
    uint64_t *iov = kmalloc(n ? n * 16 : 1);
    if (!iov)
        return -ENOMEM;
    if (copy_from_user(iov, uiov, n * IOVEC_SIZE)) {
        kfree(iov);
        return -EFAULT;
    }
    IOVECS_WIDEN(iov, n);
    long err = 0, done = 0;
    struct proc *t = pidfd_proc(pidfd, 0, &err);
    int self = t && t->mm == current->mm;
    if (!t)
        done = err;
    else if (!self && advice != MADV_COLD && advice != MADV_PAGEOUT && advice != MADV_WILLNEED &&
             advice != MADV_COLLAPSE)
        done = -EINVAL;
    else if (!self && (!ptrace_may_access(t) || !capable(CAP_SYS_NICE)))
        done = -EPERM;
    for (uint64_t i = 0; t && done >= 0 && i < n; i++) {
        uint64_t base = iov[2 * i], len = iov[2 * i + 1];
        if (len == 0)
            continue;
        long r = advise(t, base, len, advice);
        if (r < 0) {
            if (!done)
                done = r;
            break;
        }
        done += (long)len;
    }
    kfree(iov);
    return done;
}

/* process_mrelease: the memory of a process that is dying goes now. Here
   it goes when the process runs to its exit, very soon; this checks only
   that it is dying (or dead). */
long sys_process_mrelease(int pidfd, unsigned flags)
{
    if (flags)
        return -EINVAL;
    int pid = pidfd_target(pidfd, 0);
    if (pid < 0)
        return pid;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->tgid != pid)
            continue;
        struct proc *l = proc_leader(p);
        if (p->state == P_ZOMBIE || l->group_exit || (p->sig_pending & SIGBIT(SIGKILL)))
            return 0;
        return -EINVAL;
    }
    return -ESRCH;
}

/* mseal: the regions of [start, start+len), which must all be mapped */
long sys_mseal(uint64_t start, uint64_t len, uint64_t flags)
{
    if (flags || (start & (PAGE_SIZE - 1)))
        return -EINVAL;
    uint64_t rlen = PAGE_ROUND_UP(len);
    if (rlen < len || start + rlen < start || (UWORD == 4 && (start + rlen) >> 32))
        return -EINVAL;
    uint64_t end = start + rlen;
    if (end == start)
        return 0;
    struct proc *p = current;
    if (!covered(p, start, end))
        return -ENOMEM;
    if (uvm_split(p, start, end) < 0)
        return -ENOMEM;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start >= start && v->end <= end && v->start < v->end)
            v->flags |= VMA_SEALED;
    return 0;
}
