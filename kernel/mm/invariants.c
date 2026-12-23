/* Rainyday: the core's invariants, checked as it runs (ticket 0054; the
   unit CONFIG_INVARIANTS, needs the MMU). Off unless the command line says
   invariants=N: then at every Nth return to user mode (system calls,
   faults, interrupts, under the big lock: nothing is half changed there)
   the whole kernel is looked at (~1-4 ms), and a broken invariant panics
   with what broke; at every return, the returning process's own regions
   and descriptors. For tests: units.sh's quick list at invariants=50 takes
   about twice as long.
   - the allocator: free list and frames without users the same, each once
     (a double free, a lost frame); pins never above users (mm/pmm.c)
   - each address space's regions: list and tree agree, sorted and apart,
     page-aligned, in the user half; the heap one of them (mm/vma.c)
   - each mapped user page inside a region, writable only where the region
     is, executable only where it is, out of user reach in a PROT_NONE
     region, and on RAM unless the region is device memory
   - each frame's users at least the page-table entries pointing at it
     (fewer: it is freed while mapped; the count 0018 had wrap)
   - the gate (with an IOMMU): each gated device blocked, or on its own
     container's domain once that is set up; each page a domain maps
     pinned (so never freed under the device)
   - each descriptor's file alive, its count at least the descriptors
     pointing at it; address spaces and descriptor tables counted at least
     once per process sharing them
   (At least, not equal: the page cache, a sleeping system call, an fd in
   flight in a socket or an epoll set also hold them; those are not all
   listed. Fewer is the dangerous direction: a use after free.) */
#include "../proc.h"
#include "../fs.h"
#include "../kprintf.h"
#include "../panic.h"
#include "../lib/string.h"
#include "../invariants.h"
#include "../dev/vfio.h"
#include "vm.h"
#include "asm/clock.h"

int invariants_every;                   /* 0: off; N: every Nth return to user mode */
static uint64_t inv_ticks, checks, spent;      /* (returns seen; checks made and their time) */
static uint32_t *tally;                 /* page-table entries per frame (frame_index) */
static uint64_t tally_n;
static uint32_t *seen;                  /* the frames tallied this time (nseen; past SEEN: all scanned) */
static uint64_t nseen;
#define SEEN (1u << 20)

/* the files the descriptor tables point at, and how many point at each:
   open addressing, pointer keys (full: the rest are not counted) */
#define FSLOTS 16384
static struct fslot {
    struct file *f;
    uint32_t n;
} *fslots;

int invariants_param(const char *v)
{
    long n = 0;
    for (; *v >= '0' && *v <= '9'; v++)
        n = n * 10 + (*v - '0');
    if (*v || n < 0)
        return -1;
    invariants_every = (int)n;
    return 0;
}

static void broke(const char *what, struct proc *p, uint64_t va)
{
    if (p)
        kprintf("invariants: pid %d (%s), at %#lx\n", p->pid, p->name, (unsigned long)va);
    panic(what);
}

static int live(struct proc *p)
{
    return p->state == P_RUNNABLE || p->state == P_RUNNING || p->state == P_SLEEPING || p->state == P_STOPPED;
}

/* the first live process using m (the one its pages are looked at through) */
static struct proc *first_with_mm(struct mm *m)
{
    for (int i = 0; i < proc_hi; i++)
        if (live(&procs[i]) && procs[i].mm == m)
            return &procs[i];
    return 0;
}

static void tally_add(int64_t i)
{
    if ((uint64_t)i < tally_n && tally[i]++ == 0 && nseen++ < SEEN)
        seen[nseen - 1] = (uint32_t)i;
}

static void check_mm(struct proc *p)
{
    struct mm *m = p->mm;
    struct vma *v;
    const char *why = vma_audit(m, &v, 1);
    if (why)
        broke(why, p, v ? v->start : 0);
    int sharers = 0;
    for (int i = 0; i < proc_hi; i++)
        sharers += live(&procs[i]) && procs[i].mm == m;
    if (m->refs < sharers)
        broke("invariants: an address space counted fewer times than the processes using it", p, 0);
    for (uint64_t va = vm_next(m->pml4, 0, USER_TOP); va < USER_TOP; va = vm_next(m->pml4, va + PAGE_SIZE, USER_TOP)) {
        uint64_t e = vm_entry(m->pml4, va);
        v = uvm_find(p, va);
        if (!v)
            broke("invariants: a page mapped outside every region", p, va);
        if ((e & PTE_W) && !(v->prot & PROT_WRITE))
            broke("invariants: a writable page in a region that is not", p, va);
        if (!v->prot && (e & PTE_U))
            broke("invariants: a PROT_NONE region's page reachable from user mode", p, va);
        if (nx_supported && !(v->prot & PROT_EXEC) && !(e & PTE_NX))
            broke("invariants: an executable page in a region without PROT_EXEC (0061)", p, va);
        if ((v->flags & VMA_IO) && (e & (PTE_PCD | PTE_PWT)) != pte_device(v->flags & VMA_WC))
            broke("invariants: a device page neither uncached nor write-combining as its region says", p, va);
        if (!(v->flags & VMA_IO) && (e & (PTE_PCD | PTE_PWT)))
            broke("invariants: a page of RAM mapped uncached or write-combining", p, va);
        int64_t i = frame_index(PTE_ADDR(e));
        if (i < 0) {
            if (!(v->flags & VMA_IO))
                broke("invariants: a user page on memory that is neither RAM nor a device's", p, va);
        } else {
            tally_add(i);
        }
    }
}

static void check_frame(uint64_t i);
static int dma;                         /* the tally is of devices' mappings (else page tables') */

/* each tallied frame checked and its count cleared for next time */
static void check_frames(void)
{
    if (nseen > SEEN) {
        for (uint64_t i = 0; i < tally_n; i++)
            if (tally[i])
                check_frame(i);
    } else {
        for (uint64_t k = 0; k < nseen; k++)
            check_frame(seen[k]);
    }
    nseen = 0;
}

static void check_frame(uint64_t i)
{
    {
        uint64_t pa = RAM_BASE + i * PAGE_SIZE;
        if (dma && (uint32_t)frame_pins(pa) < tally[i]) {
            kprintf("invariants: frame %#lx: %d pins, %u device mappings\n", (unsigned long)pa,
                    frame_pins(pa), tally[i]);
            panic("invariants: a frame a device reaches is not pinned (freed under the device)");
        }
        if (!dma && (uint32_t)frame_refs(pa) < tally[i]) {      /* (a stuck count reads as -1: the most) */
            kprintf("invariants: frame %#lx: %d users, %u page-table entries\n", (unsigned long)pa,
                    frame_refs(pa), tally[i]);
            panic("invariants: a frame with fewer users than mappings (freed while mapped)");
        }
        tally[i] = 0;
    }
}

static struct fslot *fslot(struct file *f)
{
    uint64_t h = ((uint64_t)(unsigned long)f >> 4) * 0x9E3779B97F4A7C15ULL;
    for (uint64_t k = 0; k < FSLOTS; k++) {
        struct fslot *s = &fslots[(h + k) % FSLOTS];
        if (s->f == f || !s->f)
            return s;
    }
    return 0;
}

static void check_files(void)
{
    memset(fslots, 0, FSLOTS * sizeof *fslots);
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (!live(p) || !p->fdt)
            continue;
        int first = 1, sharers = 0;
        for (int j = 0; j < proc_hi; j++)
            if (live(&procs[j]) && procs[j].fdt == p->fdt) {
                first &= j >= i;
                sharers++;
            }
        if (!first)
            continue;                   /* (a shared table: counted with its first process) */
        if (p->fdt->refs < sharers)
            broke("invariants: a descriptor table counted fewer times than the processes using it", p, 0);
        for (int fd = 0; fd < p->fdt->max; fd++) {
            struct file *f = p->fdt->files[fd];
            if (!f)
                continue;
            if (f->refs <= 0)
                broke("invariants: a descriptor's file has no references (freed?)", p, (uint64_t)fd);
            struct fslot *s = fslot(f);
            if (s) {
                s->f = f;
                s->n++;
            }
        }
    }
    for (int k = 0; k < FSLOTS; k++)
        if (fslots[k].f && (uint32_t)fslots[k].f->refs < fslots[k].n) {
            kprintf("invariants: file %p: %d references, %u descriptors\n", (void *)fslots[k].f,
                    fslots[k].f->refs, fslots[k].n);
            panic("invariants: a file with fewer references than descriptors");
        }
}

/* at every return: the returning process's own regions and descriptors
   (cheap; a bug's window may be a system call or two, too short for the
   sampled full check) */
static void quick(struct proc *p)
{
    struct vma *v;
    /* (a process with many regions: the full check's; at each return the
       walk would make reftest's 65,530 quadratic) */
    const char *why = p->mm && p->mm->nvmas <= 512 ? vma_audit(p->mm, &v, 1) : 0;
    if (why)
        broke(why, p, v ? v->start : 0);
    if (!p->fdt)
        return;
    struct file *open[64];
    int n = 0;
    for (int fd = 0; fd < p->fdt->max; fd++) {
        struct file *f = p->fdt->files[fd];
        if (!f)
            continue;
        if (f->refs <= 0)
            broke("invariants: a descriptor's file has no references (freed?)", p, (uint64_t)fd);
        if (n == 64)
            return;                     /* (many open: the full check counts them) */
        open[n++] = f;
    }
    for (int i = 0; i < n; i++) {
        int same = 0;
        for (int j = 0; j < n; j++)
            same += open[j] == open[i];
        if (open[i]->refs < same)
            broke("invariants: a file with fewer references than descriptors", p, 0);
    }
}

static void dma_leaf(uint64_t pa, void *arg)
{
    (void)arg;
    int64_t i = frame_index(pa);
    if (i < 0) {
        kprintf("invariants: %#lx\n", (unsigned long)pa);
        panic("invariants: a device's domain maps memory that is not RAM");
    }
    tally_add(i);
}

/* the gate: devices blocked or on their own container's domain, and every
   page a domain maps pinned once per mapping (mm/pmm.c: pins <= users) */
static void check_gate(void)
{
    const char *dev;
    const char *why = vfio_audit(dma_leaf, 0, &dev);
    if (why) {
        kprintf("invariants: device %s\n", dev ? dev : "?");
        panic(why);
    }
    dma = 1;
    check_frames();
    dma = 0;
}

void invariants_tick(void)
{
    quick(current);
    if (++inv_ticks % (uint64_t)invariants_every)
        return;
    if (!tally) {                       /* (first time: the counters) */
        tally_n = frames_indexed();
        tally = kpages_alloc((tally_n * sizeof *tally + PAGE_SIZE - 1) / PAGE_SIZE);   /* (zeroed: kept so) */
        seen = kpages_alloc(SEEN * sizeof *seen / PAGE_SIZE);
        fslots = kpages_alloc((FSLOTS * sizeof *fslots + PAGE_SIZE - 1) / PAGE_SIZE);
        if (!tally || !seen || !fslots)
            panic("invariants: no memory for the counters");
    }
    uint64_t t0 = clock_ns();
    const char *why = pmm_audit(checks % 1024 == 0);    /* (the free list itself: now and then) */
    if (why)
        panic(why);
    uint64_t t1 = clock_ns();
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (live(p) && p->mm && p->mm->pml4 && first_with_mm(p->mm) == p)
            check_mm(p);
    }
    uint64_t t2 = clock_ns();
    check_frames();
    check_gate();
    uint64_t t3 = clock_ns();
    check_files();
    uint64_t t4 = clock_ns();
    checks++;
    spent += t4 - t0;
    if (checks == 1 || checks % 1000 == 0)
        kprintf("invariants: %lu checks, %lu us each (now: pmm %lu, maps %lu, frames %lu, files %lu)\n",
                (unsigned long)checks, (unsigned long)(spent / checks / 1000), (unsigned long)((t1 - t0) / 1000),
                (unsigned long)((t2 - t1) / 1000), (unsigned long)((t3 - t2) / 1000), (unsigned long)((t4 - t3) / 1000));
}
