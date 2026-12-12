/* Out of memory at a page fault (ticket 0110): as Linux's OOM killer. A
   fault that finds no free frame (uvm_fault: -ENOMEM) is not the program's
   fault, so it is not a SIGSEGV. A process is chosen and killed with
   SIGKILL instead, and the fault is tried again once that process has
   gone. The one chosen has the most resident memory, weighed by its
   oom_score_adj; -1000 is never chosen, nor init, nor the kernel's own
   (no memory of their own). While the one chosen is still dying, nobody
   else is chosen: its memory is coming back. */
#include <stdint.h>
#include "../mm.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../fs.h"

static int victim_tgid;                 /* the last one chosen, while it dies */
static uint64_t victim_tick;
#define VICTIM_WAIT (5 * HZ)
#define OOM_RECLAIM 256                 /* pages given back at a time (1 MiB) */            /* (then another, if it still has not gone) */

static uint64_t resident(struct proc *p)
{
    uint64_t n = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        n += uvm_resident(p, v->start, v->end);
    return n;
}

static int alive(int tgid)
{
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->tgid == tgid && p->mm && p->state != P_UNUSED && p->state != P_ZOMBIE)
            return 1;
    }
    return 0;
}

int oom_victim(int tgid)
{
    return victim_tgid && tgid == victim_tgid;
}

/* someone chosen (or still dying): 1, the fault may be tried again; 0:
   nobody to choose */
int oom_kill(void)
{
    if (ext2_reclaim(OOM_RECLAIM))
        return 1;                       /* (the page cache's clean pages first, as Linux reclaims) */
    if (victim_tgid && alive(victim_tgid) && ticks - victim_tick < VICTIM_WAIT)
        return 1;
    victim_tgid = 0;
    struct proc *best = 0;
    int64_t best_score = 0;
    uint64_t best_rss = 0, total = frames_total();
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE || p->state == P_EMBRYO || !p->mm ||
            proc_leader(p) != p || p->tgid == 1 || p->oom_score_adj <= -1000 || p->group_exit)
            continue;
        uint64_t rss = resident(p);
        int64_t score = (int64_t)rss + (int64_t)p->oom_score_adj * (int64_t)total / 1000;
        if (score <= 0)
            score = 1;                  /* (still a candidate, the least) */
        if (!best || score > best_score) {
            best = p;
            best_score = score;
            best_rss = rss;
        }
    }
    if (!best)
        return 0;
    kprintf("rainyday: out of memory: killed process %d (%s), %llu kB resident, oom_score_adj %d; %llu kB free\n",
            best->tgid, best->name, best_rss * 4, best->oom_score_adj, frames_free() * 4);
    victim_tgid = best->tgid;
    victim_tick = ticks;
    signal_send_process(best, SIGKILL);
    return 1;
}

/* uvm_fault for the kernel's own use of the caller's memory (a syscall's:
   futex, madvise's populate): out of memory, a process killed and the
   fault tried again as the trap does; -ENOMEM if nobody can be, or the
   caller is the one being killed */
int uvm_fault_wait(struct proc *p, uint64_t va, int write)
{
    for (;;) {
        int r = uvm_fault(p, va, write);
        if (r != -ENOMEM || p != current)
            return r;
        if (!oom_kill() || oom_victim(p->tgid))
            return -ENOMEM;
        yield();
    }
}
