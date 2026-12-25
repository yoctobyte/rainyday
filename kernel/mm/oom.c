/* Out of memory at a page fault (ticket 0110): as Linux's OOM killer. A
   fault that finds no free frame (uvm_fault: -ENOMEM) is not the program's
   fault, so it is not a SIGSEGV. A process is chosen and killed with
   SIGKILL instead, and the fault is tried again once that process has
   gone. The one chosen has the most resident memory, weighed by its
   oom_score_adj; -1000 is never chosen, nor init, nor the kernel's own
   (no memory of their own). While the one chosen is still dying, nobody
   else is chosen: its memory is coming back. */
#include "swap.h"
#include <stdint.h>
#include "../mm.h"
#include "../proc.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../fs.h"
#include "../memcg.h"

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
    return (current && current->tgid == tgid && current->oom_killed) || (victim_tgid && tgid == victim_tgid);
}

/* the process with the most memory for its oom_score_adj, of all or of a
   cgroup (and those below it); total: the pages the adjustment is a part of */
struct proc *oom_choose(struct cgroup *in, uint64_t total)
{
    struct proc *best = 0;
    int64_t best_score = 0;
    if (total > frames_total())
        total = frames_total();
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE || p->state == P_EMBRYO || !p->mm ||
            proc_leader(p) != p || p->tgid == 1 || p->oom_score_adj <= -1000 || p->group_exit)
            continue;
        if (in && !cgroup_holds(in, p))
            continue;
        int64_t score = (int64_t)resident(p) + (int64_t)p->oom_score_adj * (int64_t)total / 1000;
        if (score <= 0)
            score = 1;                  /* (still a candidate, the least) */
        if (!best || score > best_score) {
            best = p;
            best_score = score;
        }
    }
    return best;
}

void oom_kill_process(struct proc *leader)
{
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].tgid == leader->tgid)
            procs[i].oom_killed = 1;
    signal_send_process(leader, SIGKILL);
}

/* someone chosen (or still dying): 1, the fault may be tried again; 0:
   nobody to choose */
int oom_kill(void)
{
    int done;
    if (swap_wait())
        return 1;                       /* (RAM held by pages bound for a swap disk: written out, room) */
    if (memcg_oom(&done))
        return done;                    /* (a cgroup's memory.max: its own affair) */
    if (current)
        current->memstall++;            /* (psi.c: reclaim is a stall for memory) */
    uint64_t got = ext2_reclaim(OOM_RECLAIM, 0);
    if (!got)
        got = swap_reclaim(OOM_RECLAIM, 0);     /* (then programs' pages, out to swap) */
    if (current)
        current->memstall--;
    if (got)
        return 1;                       /* (the page cache's clean pages first, as Linux reclaims) */
    if (victim_tgid && alive(victim_tgid) && ticks - victim_tick < VICTIM_WAIT)
        return 1;
    victim_tgid = 0;
    struct proc *best = oom_choose(0, frames_total());
    if (!best)
        return 0;
    kprintf("rainyday: out of memory: killed process %d (%s), %llu kB resident, oom_score_adj %d; %llu kB free\n",
            best->tgid, best->name, resident(best) * 4, best->oom_score_adj, frames_free() * 4);
    victim_tgid = best->tgid;
    victim_tick = ticks;
    oom_kill_process(best);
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
