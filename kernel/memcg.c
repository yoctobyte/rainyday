/* Rainyday: the cgroup v2 memory controller (ticket 0208), CONFIG_MEMCG.

   What is counted: the pages of programs' own memory (anon), of the page
   cache (file: ext2's) and of RAM filesystems and shared memory (shmem),
   each in the cgroup of the process that first needed it, and in every
   one above it that has the controller. A frame remembers whose it is
   (pmm.c's owner: 14 bits which cgroup, 2 which kind) until its last user
   lets it go; a process that moves leaves its pages behind, as Linux's
   v2. Not counted: the kernel's own memory (page tables, inodes, socket
   buffers), and what was there before the controller was turned on.

   memory.max: a page that would take a cgroup past it gives back clean
   page cache of that cgroup first; if that does not help, the fault
   answers -ENOMEM, and the OOM killer that runs then (oom.c) looks in that
   cgroup alone. memory.oom.group kills the whole cgroup at once. There is
   no swap (no memory.swap.*), and memory.high, .low, .min and .reclaim
   are not here: absent files, not promises.

   A cgroup removed while pages of its are still in use (a tmpfs file, the
   page cache) leaves them to its parent: the slot its owner number names
   points there from then on, and is free again with its last page. */
#include "mm/swap.h"
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "memcg.h"
#include "asm/clock.h"

#define SLOTS 16384                     /* (14 bits; slot 0: nobody's) */
#define NOMAX (~0ULL)
#define RECLAIM 256                     /* pages given back at a time, at least */
#define VICTIM_WAIT (5 * HZ)

enum { EV_LOW, EV_HIGH, EV_MAX, EV_OOM, EV_KILL, EV_GROUP, EVS };

struct memcg {
    struct memcg *parent;               /* 0: only the root above */
    struct cgroup *cg;
    int refs, gone;
    int slot;
    uint64_t cur, peak, max;            /* pages, in it and below */
    uint64_t high, low, min;            /* memory.high (NOMAX: max), memory.low and memory.min, pages */
    uint32_t low_seen;                  /* the reclaim that last told its low event */
    uint64_t kind[MEMCG_KINDS];
    uint64_t ev[EVS];
    int group;                          /* memory.oom.group */
    uint64_t kill_tick;                 /* when its OOM killer last chose */
    struct inode *events;
    uint64_t swap, swap_peak, swap_max; /* swap slots its pages (and those below) hold; memory.swap.max (NOMAX) */
    uint64_t swev[2];                   /* memory.swap.events: max, fail */
};

static struct slot {
    struct memcg *m;                    /* whose the pages are now; 0: the root's (not counted) */
    uint32_t pages;                     /* still in use with this owner number */
    uint32_t swap;                      /* swap slots still counted with it */
    uint8_t taken;                      /* a live cgroup's own number */
} *slots;
static int nslots;                      /* the table's size */

static void put(struct memcg *m)
{
    if (--m->refs == 0)
        kfree(m);
}

struct memcg *memcg_new(struct cgroup *cg, struct memcg *parent)
{
    int k = 1;
    while (k < nslots && (slots[k].taken || slots[k].pages || slots[k].swap))
        k++;
    if (k >= nslots) {
        int n = nslots ? nslots * 2 : 64;
        if (n > SLOTS)
            return 0;
        struct slot *t = krealloc(slots, (size_t)n * sizeof *t);
        if (!t)
            return 0;
        memset(t + nslots, 0, (size_t)(n - nslots) * sizeof *t);
        slots = t;
        nslots = n;
    }
    struct memcg *m = kzalloc(sizeof *m);
    if (!m)
        return 0;
    m->parent = parent;
    m->cg = cg;
    m->refs = 1;
    m->slot = k;
    m->max = m->high = m->swap_max = NOMAX;
    slots[k].m = m;
    slots[k].taken = 1;
    return m;
}

void memcg_offline(struct memcg *m)
{
    m->gone = 1;
    m->events = 0;
    slots[m->slot].taken = 0;
    for (int k = 1; k < nslots; k++)    /* (its own, and those of cgroups removed below it before) */
        if (slots[k].m == m)
            slots[k].m = m->parent;     /* (counted there already) */
    put(m);
}

void memcg_events(struct memcg *m, struct inode *events)
{
    m->events = events;
}

/* an event at m: in memory.events there and above, as Linux's */
static void event(struct memcg *m, int what)
{
    for (; m; m = m->parent) {
        m->ev[what]++;
        if (m->events)
            fsn_inode(m->events, FSN_MODIFY);
    }
}

/* ---- counting ---- */

/* the first of m and those above it that n more pages would take past its limit */
static struct memcg *over(struct memcg *m, uint64_t n)
{
    for (; m; m = m->parent)
        if (m->max != NOMAX && m->cur + n > m->max)
            return m;
    return 0;
}

int memcg_owns(struct memcg *m, uint64_t pa)
{
    int k = frame_owner(pa) & (SLOTS - 1);
    for (struct memcg *o = k && k < nslots ? slots[k].m : 0; o; o = o->parent)
        if (o == m)
            return 1;
    return 0;
}

/* may reclaim made for of (0: the machine) take the frame? Not if one of
   its cgroups below of is at or under its memory.min, nor in the first
   pass (pass 0) its memory.low */
static uint32_t reclaim_seq;

void memcg_reclaim_start(void)
{
    if (!++reclaim_seq)
        reclaim_seq = 1;
}

int memcg_reclaimable(struct memcg *of, uint64_t pa, int pass)
{
    int k = frame_owner(pa) & (SLOTS - 1);
    struct memcg *o = k && k < nslots ? slots[k].m : 0;
    if (of && !memcg_owns(of, pa))
        return 0;
    for (struct memcg *g = o; g && g != of; g = g->parent) {
        if (g->min && g->cur <= g->min)
            return 0;
        if (g->low && g->cur <= g->low) {
            if (pass == 0)
                return 0;
            if (g->low_seen != reclaim_seq) {
                g->low_seen = reclaim_seq;
                event(g, EV_LOW);
            }
        }
    }
    return 1;
}

/* ---- swap (mm/swap.c): slots counted to the cgroup whose page went out
   (as Linux: a fork's child naming the same slot adds nothing) ---- */
int memcg_swap_charge(uint64_t pa)
{
    int k = frame_owner(pa) & (SLOTS - 1);
    struct memcg *m = k && k < nslots ? slots[k].m : 0;
    if (!m)
        return 0;
    for (struct memcg *g = m; g; g = g->parent)
        if (g->swap_max != NOMAX && g->swap + 1 > g->swap_max) {
            for (struct memcg *h = g; h; h = h->parent) {
                h->swev[0]++;
                h->swev[1]++;
            }
            return -1;
        }
    for (struct memcg *g = m; g; g = g->parent)
        if (++g->swap > g->swap_peak)
            g->swap_peak = g->swap;
    slots[k].swap++;
    return k;
}

void memcg_swap_uncharge(int k)
{
    if (k <= 0 || k >= nslots || !slots[k].swap)
        return;
    slots[k].swap--;
    for (struct memcg *g = slots[k].m; g; g = g->parent)
        if (g->swap)
            g->swap--;
}

void memcg_swap_fail(uint64_t pa)
{
    int k = frame_owner(pa) & (SLOTS - 1);
    for (struct memcg *g = k && k < nslots ? slots[k].m : 0; g; g = g->parent)
        g->swev[1]++;
}

/* the page cache's clean pages first, then programs' pages out to swap
   (mm/swap.c), as Linux reclaims file pages before anonymous ones */
static uint64_t give_back(uint64_t want, struct memcg *of)
{
    uint64_t n = ext2_reclaim(want, of);
    if (n < want)
        n += swap_reclaim(want - n, of);
    return n;
}

/* ext2_reclaim, the caller counted as stalled for memory meanwhile (psi.c) */
static uint64_t reclaim(uint64_t want, struct memcg *of)
{
    if (current)
        current->memstall++;
    uint64_t n = give_back(want, of);
    if (current)
        current->memstall--;
    return n;
}

/* the first of m and those above it that is past its memory.high */
static struct memcg *above_high(struct memcg *m)
{
    for (; m; m = m->parent)
        if (m->high != NOMAX && m->cur > m->high)
            return m;
    return 0;
}

int memcg_charge(struct proc *p, uint64_t pa, uint64_t n, int kind, int how)
{
    struct memcg *m = p ? cgroup_memcg(p) : 0, *full;
    if (current)
        memcg_forget(current);
    if (!m)
        return 0;
    while (how != MEMCG_FORCE && (full = over(m, n))) {
        if (how == MEMCG_TRY)
            return -ENOMEM;
        event(full, EV_MAX);
        if (reclaim(n > RECLAIM ? n : RECLAIM, full))
            continue;
        if (current) {
            full->refs++;
            current->mem_over = full;
        }
        return -ENOMEM;
    }
    for (uint64_t i = 0; i < n; i++)
        frame_own(pa + i * PAGE_SIZE, (uint16_t)(m->slot | kind << 14));
    slots[m->slot].pages += (uint32_t)n;
    for (; m; m = m->parent) {
        m->cur += n;
        m->kind[kind] += n;
        if (m->cur > m->peak)
            m->peak = m->cur;
    }
    struct memcg *h = above_high(cgroup_memcg(p));
    if (h && p == current) {
        p->mem_high_pages += (uint32_t)n;
        if (!p->mem_high) {
            event(h, EV_HIGH);
            h->refs++;
            p->mem_high = h;            /* (memcg_high_wait, on its way back to user mode) */
        }
    }
    return 0;
}

/* user_return's, after a page took a cgroup past its memory.high: that
   cgroup's cache given back; still over, a sleep (killable) */
void memcg_high_wait(void)
{
    struct proc *p = current;
    struct memcg *h = p->mem_high;
    p->mem_high = 0;
    if (!h)
        return;
    if (!h->gone && h->high != NOMAX && h->cur > h->high)
        reclaim(h->cur - h->high > RECLAIM ? h->cur - h->high : RECLAIM, h);
    uint64_t pages = p->mem_high_pages;
    p->mem_high_pages = 0;
    if (!h->gone && h->high != NOMAX && h->cur > h->high) {
        /* as Linux's penalty: the overage's square, times the pages
           since the last wait (a second for 1 page at twice the limit),
           none under 10 ms, at most 2 s */
        uint64_t f = (h->cur - h->high) * 1024 / (h->high ? h->high : 1);
        if (f > 4096)
            f = 4096;
        uint64_t ms = (f * f * (pages > 4096 ? 4096 : pages) * 1000) >> 20;
        if (ms > 2000)
            ms = 2000;
        if (ms < 10) {
            put(h);
            return;
        }
        p->memstall++;
        sleep_killable_ns(&h->high, clock_ns() + ms * 1000000ULL);
        p->memstall--;
    }
    put(h);
}

void memcg_uncharge(uint16_t owner, uint64_t n)
{
    struct slot *s = &slots[owner & (SLOTS - 1)];
    s->pages -= (uint32_t)n;
    for (struct memcg *m = s->m; m; m = m->parent) {
        m->cur -= n;
        m->kind[owner >> 14] -= n;
    }
}

/* ---- at the limit ---- */

void memcg_exit(struct proc *p)
{
    memcg_forget(p);
    if (p->mem_high) {
        put(p->mem_high);
        p->mem_high = 0;
    }
}

void memcg_forget(struct proc *p)
{
    if (p->mem_over) {
        put(p->mem_over);
        p->mem_over = 0;
    }
}

/* a process of m's cgroup killed; 1: done, or one is dying already; 0: none to kill */
static int kill_in(struct memcg *m)
{
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].oom_killed && procs[i].mm && procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE &&
            ticks - m->kill_tick < VICTIM_WAIT && cgroup_holds(m->cg, &procs[i]))
            return 1;
    event(m, EV_OOM);
    struct proc *v = oom_choose(m->cg, m->max);
    if (!v)
        return 0;
    m->kill_tick = ticks;
    /* oom.group of the victim's cgroup or one above it, up to m: the highest one's all */
    struct memcg *all = 0, *at = cgroup_memcg(v);
    for (struct memcg *g = at; g; g = g == m ? 0 : g->parent)
        if (g->group)
            all = g;
    kprintf("rainyday: a cgroup out of memory (memory.max %llu kB): killed process %d (%s)%s\n",
            (unsigned long long)(m->max * (PAGE_SIZE / 1024)), v->tgid, v->name, all ? " and its cgroup" : "");
    if (!all) {
        event(at, EV_KILL);
        oom_kill_process(v);
        return 1;
    }
    event(all, EV_GROUP);
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || p->state == P_ZOMBIE || !p->mm || proc_leader(p) != p || p->tgid == 1 ||
            p->oom_score_adj <= -1000 || !cgroup_holds(all->cg, p))
            continue;
        event(cgroup_memcg(p), EV_KILL);
        oom_kill_process(p);
    }
    return 1;
}

int memcg_oom(int *done)
{
    struct memcg *m = current ? current->mem_over : 0;
    if (!m)
        return 0;
    current->mem_over = 0;
    *done = m->gone || !over(m, 1) || kill_in(m);   /* (room again meanwhile: tried again) */
    put(m);
    return 1;
}

int memcg_room(uint64_t pages)
{
    for (;;) {
        struct memcg *full = current ? over(cgroup_memcg(current), pages) : 0;
        if (!full)
            return 0;
        event(full, EV_MAX);
        if (reclaim(pages > RECLAIM ? pages : RECLAIM, full))
            continue;
        if (pages > full->max || !kill_in(full) || current->oom_killed)
            return -ENOMEM;             /* (more than it may ever have: nobody's death helps) */
        yield();
    }
}

/* ---- the files ---- */

long memcg_show(struct memcg *m, int what, char *s, size_t size)
{
    unsigned long long pg = PAGE_SIZE;
    switch (what) {
    case MEMCG_F_CURRENT: return ksnprintf(s, size, "%llu\n", m->cur * pg);
    case MEMCG_F_PEAK:    return ksnprintf(s, size, "%llu\n", m->peak * pg);
    case MEMCG_F_GROUP:   return ksnprintf(s, size, "%d\n", m->group);
    case MEMCG_F_HIGH:
        return m->high == NOMAX ? ksnprintf(s, size, "max\n") : ksnprintf(s, size, "%llu\n", m->high * pg);
    case MEMCG_F_LOW:     return ksnprintf(s, size, "%llu\n", m->low * pg);
    case MEMCG_F_MIN:     return ksnprintf(s, size, "%llu\n", m->min * pg);
    case MEMCG_F_MAX:
        return m->max == NOMAX ? ksnprintf(s, size, "max\n") : ksnprintf(s, size, "%llu\n", m->max * pg);
    case MEMCG_F_SWAP_CURRENT: return ksnprintf(s, size, "%llu\n", m->swap * pg);
    case MEMCG_F_SWAP_PEAK:    return ksnprintf(s, size, "%llu\n", m->swap_peak * pg);
    case MEMCG_F_SWAP_MAX:
        return m->swap_max == NOMAX ? ksnprintf(s, size, "max\n") : ksnprintf(s, size, "%llu\n", m->swap_max * pg);
    case MEMCG_F_SWAP_EVENTS:
        return ksnprintf(s, size, "high 0\nmax %llu\nfail %llu\n", (unsigned long long)m->swev[0],
                         (unsigned long long)m->swev[1]);
    case MEMCG_F_EVENTS:
        return ksnprintf(s, size, "low %llu\nhigh %llu\nmax %llu\noom %llu\noom_kill %llu\noom_group_kill %llu\n",
                         (unsigned long long)m->ev[EV_LOW], (unsigned long long)m->ev[EV_HIGH],
                         (unsigned long long)m->ev[EV_MAX], (unsigned long long)m->ev[EV_OOM],
                         (unsigned long long)m->ev[EV_KILL], (unsigned long long)m->ev[EV_GROUP]);
    case MEMCG_F_STAT: {
        /* (cache nothing holds on to is "inactive": what docker stats takes off the use) */
        unsigned long long a = m->kind[MEMCG_ANON] * pg, f = m->kind[MEMCG_FILE] * pg, t = m->kind[MEMCG_SHMEM] * pg;
        return ksnprintf(s, size, "anon %llu\nfile %llu\nshmem %llu\ninactive_anon %llu\nactive_anon 0\n"
                                  "inactive_file %llu\nactive_file 0\nunevictable 0\n", a, f + t, t, a + t, f);
    }
    }
    return -EINVAL;
}

/* bytes, with K, M or G behind it, or "max": pages (rounded down) */
static int bytes(const char *w, uint64_t *out)
{
    if (strcmp(w, "max") == 0) {
        *out = NOMAX;
        return 0;
    }
    uint64_t v = 0;
    if (*w < '0' || *w > '9')
        return -EINVAL;
    for (; *w >= '0' && *w <= '9'; w++) {
        if (v > (~0ULL >> 1) / 10 - 1)
            return -EINVAL;
        v = v * 10 + (uint64_t)(*w - '0');
    }
    int up = *w == 'K' || *w == 'k' ? 10 : *w == 'M' || *w == 'm' ? 20 : *w == 'G' || *w == 'g' ? 30 : 0;
    if (up)
        w++;
    if (*w || v > (~0ULL >> 1) >> up)
        return -EINVAL;
    *out = (v << up) / PAGE_SIZE;
    return 0;
}

int memcg_set(struct memcg *m, int what, const char *w)
{
    if (what == MEMCG_F_GROUP) {
        if ((*w != '0' && *w != '1') || w[1])
            return -EINVAL;
        m->group = *w == '1';
        return 0;
    }
    uint64_t v;
    int r = bytes(w, &v);
    if (r < 0)
        return r;
    switch (what) {
    case MEMCG_F_HIGH:                  /* (room made now, as far as cache goes: as Linux) */
        m->high = v;
        if (v != NOMAX && m->cur > v)
            give_back(m->cur - v, m);
        return 0;
    case MEMCG_F_LOW:
        m->low = v == NOMAX ? ~0ULL >> 1 : v;
        return 0;
    case MEMCG_F_MIN:
        m->min = v == NOMAX ? ~0ULL >> 1 : v;
        return 0;
    case MEMCG_F_RECLAIM: {             /* so much given back now, or -EAGAIN */
        if (v == NOMAX || !v)
            return -EINVAL;
        uint64_t got = 0;
        for (int i = 0; i < 4 && got < v; i++) {
            uint64_t k = give_back(v - got, m);
            if (!k)
                break;
            got += k;
        }
        return got >= v ? 0 : -EAGAIN;
    }
    case MEMCG_F_SWAP_MAX:              /* (nothing brought back: what is out stays, as Linux) */
        m->swap_max = v;
        return 0;
    case MEMCG_F_MAX:
        break;
    default:
        return -EINVAL;
    }
    m->max = v;
    m->refs++;                          /* below what it uses: room made now, as Linux */
    while (!m->gone && m->max != NOMAX && m->cur > m->max) {
        if (reclaim(m->cur - m->max, m))
            continue;
        if (!kill_in(m) || current->oom_killed || signal_pending(current))
            break;
        yield();
    }
    put(m);
    return 0;
}
