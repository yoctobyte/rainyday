/* Rainyday: pressure stall information (ticket 0211), as Linux's PSI
   files read, and the load average.

   Sampled, not measured: at each timer tick every thread is looked at.
   One waiting for a CPU (runnable, not running), one in memory reclaim or
   held at a memory.high (memstall: memcg.c, ext2's reclaim), one waiting
   for a disk (iostall: blk_io, the block cache's I/O waits). For the
   machine and each of its cgroups: "some" while at least one of its
   threads waits for that, "full" while all of its non-idle threads do
   (for the CPU, the machine's full is 0, as Linux's). A tick that sees it
   counts a tick's time; avg10, avg60 and avg300 every 2 s, as Linux. So
   stalls shorter than a tick are counted by chance, in proportion.

   The load average: every 5 s, the threads running, runnable or in an
   uninterruptible sleep, into Linux's three decaying averages. */
#include <stdint.h>
#include "proc.h"
#include "psi.h"
#include "kprintf.h"
#include "fs.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "cgroup.h"

static struct psi sys_psi;
static void trigs_look(void);
static struct psi_trig *trigs;
static uint32_t look;
static uint64_t since_load;
static unsigned long avenrun[3];

#define TICK_NS (1000000000ULL / HZ)
#define AVG_TICKS (2 * HZ)
#define LOAD_TICKS (5 * HZ + 1)         /* (Linux's LOAD_FREQ) */
#define FSHIFT 11
#define FIXED_1 (1UL << FSHIFT)

/* e^(-2/10), e^(-2/60), e^(-2/300) in 11 bits (Linux's psi.c) */
static const uint32_t exp_avg[3] = { 1677, 1981, 2034 };
/* e^(-5/60), e^(-5/300), e^(-5/900) (Linux's loadavg) */
static const unsigned long exp_load[3] = { 1884, 2014, 2037 };

static void reset(struct psi *ps)
{
    ps->seen = look;
    ps->run = ps->cpuwait = ps->mem = ps->io = ps->nonidle = ps->busy = 0;
}

static void count(struct psi *ps, struct proc *p)
{
    if (ps->seen != look)
        reset(ps);
    int running = p->state == P_RUNNING, waiting = p->state == P_RUNNABLE && !p->on_cpu;
    int mem = p->memstall != 0, io = p->iostall != 0 && !mem;
    if (!(running || waiting || mem || io))
        return;
    ps->nonidle++;
    ps->run += running;
    ps->cpuwait += waiting;
    ps->mem += mem;
    ps->io += io;
    ps->busy += running && !mem && !io;
}

/* what the look saw, as n ticks' time */
static void add(struct psi *ps, uint64_t n, int machine)
{
    if (ps->seen != look)
        reset(ps);
    uint64_t t = n * TICK_NS;
    if (ps->cpuwait) {
        ps->total[PSI_CPU][PSI_SOME] += t;
        if (!machine && ps->cpuwait == ps->nonidle)
            ps->total[PSI_CPU][PSI_FULL] += t;
    }
    if (ps->mem) {
        ps->total[PSI_MEM][PSI_SOME] += t;
        if (ps->mem == ps->nonidle)
            ps->total[PSI_MEM][PSI_FULL] += t;
    }
    if (ps->io) {
        ps->total[PSI_IO][PSI_SOME] += t;
        if (ps->io + ps->mem == ps->nonidle && !ps->busy && !ps->cpuwait)
            ps->total[PSI_IO][PSI_FULL] += t;
    }
}

/* the averages brought up to now: one step each 2 s gone by, the first
   with what was stalled since the last, the rest (an idle cgroup's) with 0 */
static void average(struct psi *ps)
{
    uint64_t k = (ticks - ps->avg_at) / AVG_TICKS;
    if (!k)
        return;
    uint64_t window_ns = (ticks - ps->avg_at) * TICK_NS;
    ps->avg_at += k * AVG_TICKS;
    for (int r = 0; r < PSI_RES; r++)
        for (int f = 0; f < 2; f++) {
            uint64_t d = ps->total[r][f] - ps->last[r][f];
            ps->last[r][f] = ps->total[r][f];
            if (d > window_ns)
                d = window_ns;
            uint64_t pct = d * 1000000 / window_ns * k;         /* (percent x 10000, in the first step) */
            if (pct > 1000000)
                pct = 1000000;
            for (int w = 0; w < 3; w++)
                for (uint64_t i = 0; i < k && i < 2000; i++)
                    ps->avg[r][f][w] = (uint32_t)((ps->avg[r][f][w] * (uint64_t)exp_avg[w] +
                                                   (i ? 0 : pct) * (FIXED_1 - exp_avg[w])) >> FSHIFT);
            if (k >= 2000)
                ps->avg[r][f][0] = ps->avg[r][f][1] = ps->avg[r][f][2] = 0;
        }
}

#define MAXCG 512                       /* (cgroups looked at in one tick; more: not counted that tick) */

void psi_tick(uint64_t n)
{
    static struct psi *touched[MAXCG];
    int nt = 0;
    if (!++look)
        look = 1;
    unsigned long active = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_EMBRYO || p->state == P_ZOMBIE)
            continue;
        if (p->mm && (p->state == P_RUNNING || p->state == P_RUNNABLE || (p->state == P_SLEEPING && p->nointr)))
            active++;                   /* (programs: the kernel's own threads wait uninterruptibly for work) */
        count(&sys_psi, p);
        struct psi *chain[16];
        int k = cgroup_psi(p, chain, 16);
        for (int j = 0; j < k; j++) {
            if (chain[j]->seen != look && nt < MAXCG)
                touched[nt++] = chain[j];
            count(chain[j], p);
        }
    }
    average(&sys_psi);
    add(&sys_psi, n, 1);
    for (int j = 0; j < nt; j++) {
        average(touched[j]);
        add(touched[j], n, 0);
    }
    if (trigs)
        trigs_look();
    if ((since_load += n) >= LOAD_TICKS) {
        since_load = 0;
        for (int w = 0; w < 3; w++)
            avenrun[w] = (avenrun[w] * exp_load[w] + active * FIXED_1 * (FIXED_1 - exp_load[w])) >> FSHIFT;
    }
}

/* ---- triggers ----

   As Linux's: the stall time of one kind (some or full) of one resource
   in a sliding window, estimated as what grew since the window began
   plus the last window's growth for the part of it still in this one;
   past the threshold, an event, at most one each window. Looked at every
   tick. A trigger belongs to the open file it was written to. */
struct psi_trig {
    struct psi_trig *next;
    struct psi *ps;                     /* 0: the machine's */
    struct cgroup *cg;                  /* held (0: the machine's, or the root cgroup's) */
    int res, full;
    uint64_t thresh, win;               /* ns */
    uint64_t win_at, win_val, prev;     /* the window's start (ns), the total then, the last window's growth */
    uint64_t last_event;                /* ns, 0: none yet */
    uint64_t seen_val;                  /* the total at the last look */
    int event;                          /* told at the next poll */
};

static uint64_t tick_ns(void)
{
    return ticks * TICK_NS;
}

static void trig_look(struct psi_trig *t, uint64_t now)
{
    struct psi *ps = t->ps ? t->ps : &sys_psi;
    uint64_t val = ps->total[t->res][t->full];
    uint64_t el = now - t->win_at;
    if (el >= t->win) {
        t->prev = val - t->win_val;
        t->win_at = now;
        t->win_val = val;
        el = 0;
    }
    uint64_t growth = val - t->win_val;
    if (t->prev && el < t->win)
        growth += t->prev * (t->win - el) / t->win;
    int grew = val != t->seen_val;      /* (as Linux: only a look that saw new stall time tells) */
    t->seen_val = val;
    if (growth < t->thresh || !grew)
        return;
    if (t->last_event && now < t->last_event + t->win)
        return;                         /* (one a window) */
    t->last_event = now;
    t->event = 1;
    wakeup(&poll_chan);
}

static void trigs_look(void)
{
    uint64_t now = tick_ns();
    for (struct psi_trig *t = trigs; t; t = t->next)
        trig_look(t, now);
}

long psi_trig_write(struct file *f, const void *buf, uint64_t n)
{
    struct inode *ip = f->inode;
    int res;
    struct psi *ps = 0;
    if (ip->psi_res)
        res = ip->psi_res - 1;
    else if (!cgroup_pressure_file(ip, &res, 0, 0))
        return -EINVAL;
    if (!n)
        return -EINVAL;
    char w[32];
    uint64_t k = n < sizeof w ? n : sizeof w;
    memcpy(w, buf, k);                  /* (file_write's: checked or copied already) */
    w[k - 1] = 0;                       /* (as Linux: the last byte, a NUL or a newline, is not read) */
    int full;
    const char *c = w;
    if (!memcmp(c, "some ", 5))
        full = 0;
    else if (!memcmp(c, "full ", 5))
        full = 1;
    else
        return -EINVAL;
    c += 5;
    uint64_t v[2];
    for (int i = 0; i < 2; i++) {
        while (*c == ' ')
            c++;
        const char *b = c;
        for (v[i] = 0; *c >= '0' && *c <= '9' && v[i] < (1ULL << 40); c++)
            v[i] = v[i] * 10 + (uint64_t)(*c - '0');
        if (c == b)
            return -EINVAL;
    }
    while (*c == ' ' || *c == '\n')
        c++;
    if (*c)
        return -EINVAL;
    uint64_t thresh = v[0], win = v[1];
    if (win < 500000 || win > 10000000 || !thresh || thresh > win)
        return -EINVAL;
    if (!capable(CAP_SYS_RESOURCE) && win % 2000000)
        return -EINVAL;                 /* (an unprivileged trigger's window: whole 2 s, as Linux) */
    if (f->psi_trig)
        return -EBUSY;
    struct psi_trig *t = kzalloc(sizeof *t);
    if (!t)
        return -ENOMEM;
    if (!ip->psi_res)
        cgroup_pressure_file(ip, &res, &ps, &t->cg);
    t->ps = ps;
    t->res = res;
    t->full = full;
    t->thresh = thresh * 1000;
    t->win = win * 1000;
    t->win_at = tick_ns();
    t->win_val = t->seen_val = (ps ? ps : &sys_psi)->total[res][full];
    t->next = trigs;
    trigs = t;
    f->psi_trig = t;
    return (long)n;
}

int psi_trig_poll(struct file *f)
{
    struct psi_trig *t = f->psi_trig;
    int ev = POLLIN | POLLOUT | 0x40 | 0x100;
    if (!t || cgroup_gone(t->cg))
        return ev | POLLERR | POLLPRI;  /* (as Linux: no trigger, or its cgroup gone) */
    if (t->event) {
        t->event = 0;
        ev |= POLLPRI;
    }
    return ev;
}

void psi_trig_free(struct file *f)
{
    struct psi_trig *t = f->psi_trig;
    f->psi_trig = 0;
    for (struct psi_trig **pp = &trigs; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    cgroup_put(t->cg);
    kfree(t);
}

void psi_loadavg(unsigned long *one, unsigned long *five, unsigned long *fifteen)
{
    *one = avenrun[0];
    *five = avenrun[1];
    *fifteen = avenrun[2];
}

static const char *names[2] = { "some", "full" };

long psi_show(struct psi *ps, int res, char *s, size_t size)
{
    if (!ps)
        ps = &sys_psi;
    average(ps);
    long len = 0;
    for (int f = 0; f < 2 && (size_t)len < size; f++) {
        uint32_t *a = ps->avg[res][f];
        len += ksnprintf(s + len, size - (size_t)len, "%s avg10=%u.%02u avg60=%u.%02u avg300=%u.%02u total=%llu\n",
                         names[f], a[0] / 10000, a[0] / 100 % 100, a[1] / 10000, a[1] / 100 % 100,
                         a[2] / 10000, a[2] / 100 % 100, (unsigned long long)(ps->total[res][f] / 1000));
    }
    return len;
}
