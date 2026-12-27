/* Rainyday: a process's memory without an MMU (ticket 0005). Every address is
 * a bus address, the same for the kernel and every process; nothing is
 * protected and nothing faults. A region (mm/vma.c) is memory that is
 * there: the kernel reaches a process's memory directly, so the uvm calls
 * that move pages between page tables have little to do here.
 *
 * What a no-MMU system cannot do, it refuses: fork's copy (two processes
 * would want the same addresses: vfork and clone with CLONE_VM work),
 * device mappings. Programs are loaded by mm/nommu_exec.c.
 */
#include "../proc.h"
#include "../mm.h"
#include "../errno.h"
#include "../lib/string.h"
#include "../fs.h"
#include "../kprintf.h"
#include "asm/layout.h"
#ifdef ARCH_USER_WINDOW
#include "../window.h"
#endif

uint64_t page_tables;                   /* (none: /proc/meminfo's PageTables is 0) */
uint64_t huge_pages;                    /* (none either: AnonHugePages 0) */
int thp_enabled;                        /* (never: sysfs shows it) */
int randomize_va_space;                 /* (no address-space layout to randomise) */

int uvm_fault(struct proc *p, uint64_t va, int write)
{
    (void)p; (void)va; (void)write;
    return -1;                          /* nothing is filled in on demand */
}

int uvm_fault_wait(struct proc *p, uint64_t va, int write)
{
    return uvm_fault(p, va, write);
}

/* a debugger's or /proc/<pid>/mem's access to t's memory: within its regions */
long uvm_access(struct proc *t, struct mm *m, uint64_t va, void *buf, uint64_t n, int write, int force)
{
    if (!m || t->mm != m)
        return -EFAULT;
    struct vma *v = uvm_find(t, va);
    if (!v || (!force && !(v->prot & (write ? PROT_WRITE : PROT_READ))))
        return -EFAULT;
    if (n > v->end - va)
        n = v->end - va;
    if (write)
        memcpy((void *)(unsigned long)va, buf, n);
    else
        memcpy(buf, (const void *)(unsigned long)va, n);
    return (long)n;
}

int uvm_protect_pages(struct proc *p, uint64_t lo, uint64_t hi, int prot)
{
    (void)p; (void)lo; (void)hi; (void)prot;
    return 0;                           /* (no protection to change) */
}

int uvm_copy(struct proc *dst, struct proc *src)
{
    (void)dst; (void)src;
    return -1;                          /* fork: the child would need the parent's addresses */
}

/* Nothing faults here, so a stack that runs past its end writes over
   whatever lies below it (a kernel block, another process's memory). Its
   lowest words hold a pattern (nommu_exec.c); a system call that finds
   them changed sends SIGSEGV, as a guard page's fault would. Late (the
   writes were made), but the process stops, and it is said why. */
void ustack_check(struct proc *p)
{
    struct mm *m = p->mm;
    if (!m || !m->stack_guard)
        return;
    const uint32_t *g = (const uint32_t *)(unsigned long)m->stack_guard;
    for (int i = 0; i < USTACK_GUARD_WORDS; i++)
        if (g[i] != USTACK_GUARD) {
            kprintf("rainyday: pid %d (%s): its stack overflowed (%llu KiB: PT_GNU_STACK)\n", p->pid, p->name,
                    (unsigned long long)((m->stack_top - m->stack_guard) >> 10));
            m->stack_guard = 0;
            signal_send(p, SIGSEGV);
            return;
        }
}

void uvm_init(void)
{
}

int uvm_space_new(struct mm *m)
{
    (void)m;
    return 0;
}

static void release(uint64_t lo, uint64_t hi);

/* the process's memory goes: its regions are blocks the loader or mmap
   took, in RAM or the arch's bulk memory (code in flash is neither, and
   stays) */
void uvm_space_free(struct mm *m)
{
    for (struct vma *v = m->vmas; v; v = v->next)
        release(v->start, v->end);
#ifdef ARCH_USER_WINDOW
    window_free(m->win);                /* (its pages are its own; the code's flash stays) */
    m->win = 0;
#endif
}

/* a program at fixed addresses needs its window (arch/xtensa/window.c) */
void uvm_switch(struct mm *m)
{
#ifdef ARCH_USER_WINDOW
    window_switch(m ? m->win : 0);
#else
    (void)m;
#endif
}

void uvm_leave(void)
{
}

/* the memory at va (the "frame" is the page itself) */
uint64_t uvm_lookup(struct proc *p, uint64_t va)
{
    return uvm_find(p, va) ? PAGE_ROUND_DOWN(va) : 0;
}

uint64_t uvm_next(struct proc *p, uint64_t va, uint64_t end)
{
    for (va = PAGE_ROUND_DOWN(va); va < end; va += PAGE_SIZE)
        if (uvm_find(p, va))
            return va;                  /* (what a region covers is there) */
    return end;
}

uint64_t uvm_resident(struct proc *p, uint64_t lo, uint64_t hi)
{
    (void)p;
    return (hi - lo) / PAGE_SIZE;       /* all of it, always */
}

/* memory in [lo, hi) that no region of p covers any more (unmapped, or a
   placement that did not become a region) goes back; memory still mapped
   stays (MADV_DONTNEED keeps it, as on Linux without an MMU) */
static void release(uint64_t lo, uint64_t hi)
{
    if (lo >= hi)
        return;
    if (arch_bulk_free((uint32_t)lo, (uint32_t)(hi - lo)))
        return;
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE)
        if (va - RAM_BASE < RAM_SIZE)
            frame_free(V2P((void *)(unsigned long)va));
}

void uvm_file_shrunk(struct inode *ip, uint64_t size)
{
    (void)ip; (void)size;              /* (no page tables: a mapping is the file's own memory) */
}

void uvm_discard(struct proc *p, uint64_t lo, uint64_t hi)
{
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    uint64_t run = lo;                  /* the start of the current unmapped run */
    for (uint64_t va = lo; va < hi; va += PAGE_SIZE)
        if (uvm_find(p, va)) {
            release(run, va);
            run = va + PAGE_SIZE;
        }
    release(run, hi);
}

/* ---- placing mappings: the address is the memory's -------------------- */

long uvm_place(struct proc *p, uint64_t addr, uint64_t len, int fixed)
{
    (void)p; (void)addr;
    if (fixed)
        return -EINVAL;                 /* no address can be chosen (Linux without an MMU: the same) */
    len = PAGE_ROUND_UP(len);
    uint32_t va = arch_bulk_alloc((uint32_t)len);
    if (!va) {
        uint64_t pa = frames_alloc_contig(len / PAGE_SIZE, PAGE_SIZE);
        if (!pa)
            return -ENOMEM;
        va = (uint32_t)(unsigned long)P2V(pa);
    }
    return (long)va;
}

long uvm_place_like(struct proc *p, uint64_t addr, uint64_t len, uint64_t like)
{
    (void)like;
    return uvm_place(p, addr, len, 0);
}

/* a file mapping: its bytes copied in now (private; a shared writable
   one cannot be had without an MMU) */
int uvm_populate(struct proc *p, struct vma *v)
{
    (void)p;
    if (v->shared && (v->prot & PROT_WRITE))
        return -1;
    long n = fs_read(v->ip, v->off, (void *)(unsigned long)v->start, v->end - v->start);
    return n < 0 ? -1 : 0;              /* (past the file's end: the zeros it was given) */
}

int uvm_grow(struct proc *p, uint64_t from, uint64_t to)
{
    (void)p; (void)from; (void)to;
    return -ENOMEM;                     /* what follows a block is not the process's */
}

int uvm_install(struct proc *p, uint64_t va, uint64_t pa, int write)
{
    (void)p; (void)va; (void)pa; (void)write;
    return -ENOMEM;                     /* no page to put anywhere else */
}

/* mremap's move: the new block gets a copy (pointers into the old one
   are wrong after a move with an MMU too) */
int uvm_move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len)
{
    (void)p;
    memmove((void *)(unsigned long)to, (const void *)(unsigned long)from, len);
    return 0;
}

long uvm_map_device(struct proc *p, uint64_t len, int prot, uint64_t pa, int wc, struct file *hold)
{
    (void)p; (void)len; (void)prot; (void)pa; (void)wc; (void)hold;
    return -ENODEV;
}

/* ---- the kernel's own large blocks: contiguous memory ----------------
   PSRAM first, when there is some (a block of pages in a row is rare in
   the small SRAM, and SRAM is kept for what must be fast); else frames */

void *kpages_alloc(uint64_t pages)
{
    uint32_t b = arch_bulk_alloc((uint32_t)(pages * PAGE_SIZE));
    if (b)
        return (void *)(unsigned long)b;
    uint64_t pa = frames_alloc_contig(pages, PAGE_SIZE);
    return pa ? P2V(pa) : 0;
}

int kpages_nx(void) { return 0; }        /* (no MMU) */

void kpages_free(void *p, uint64_t pages)
{
    if (arch_bulk_free((uint32_t)(unsigned long)p, (uint32_t)(pages * PAGE_SIZE)))
        return;
    for (uint64_t i = 0; i < pages; i++)
        frame_free(V2P(p) + i * PAGE_SIZE);
}

uint64_t kpages_span(void)
{
    return 0;                           /* no address range of their own */
}

void uvm_flush_mapped(void)             /* (no page tables: nothing marks a page) */
{
}
