/* Gibux: a process's user memory. Every valid user address lies in a region
 * (struct vma): the ELF segments, the heap, the stack, and each mmap. Pages
 * are filled in on first touch by the page-fault handler (uvm_fault), except
 * where the ELF loader copies file bytes in up front. A user pointer handed
 * to a syscall is valid when its whole range lies in regions (uvm_range_ok);
 * the kernel then dereferences it directly and takes the same faults.
 */
#include "../proc.h"
#include "../mm.h"
#include "vm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../fs.h"

/* a copy of v's description (not its pages): the file is held again */
static struct vma *vma_clone(struct vma *v)
{
    struct vma *n = kmalloc(sizeof *n);
    if (!n)
        return 0;
    *n = *v;
    if (n->ip)
        inode_hold(n->ip);
    return n;
}

/* a region goes: what a shared writable mapping changed goes to the disk */
static void vma_free(struct vma *v)
{
    if (v->ip) {
        if (v->shared && (v->prot & PROT_WRITE))
            fs_writeback(v->ip);
        inode_drop(v->ip);
    }
    kfree(v);
}

void uvm_free_list(struct vma *v)
{
    while (v) {
        struct vma *next = v->next;
        vma_free(v);
        v = next;
    }
}

/* sync, msync: write back the shared writable file mappings of mm (all of
   them, or those meeting [lo, hi)) */
void uvm_writeback(struct mm *m, uint64_t lo, uint64_t hi)
{
    for (struct vma *v = m->vmas; v; v = v->next)
        if (v->ip && v->shared && (v->prot & PROT_WRITE) && v->start < hi && v->end > lo)
            fs_writeback(v->ip);
}

struct vma *uvm_new(struct proc *p, uint64_t start, uint64_t end, int prot)
{
    start = PAGE_ROUND_DOWN(start);
    end = PAGE_ROUND_UP(end);
    if (start > end || end > USER_TOP)
        return 0;
    struct vma *v = kmalloc(sizeof *v);
    if (!v)
        return 0;
    v->start = start;
    v->end = end;
    v->prot = prot;
    v->shared = 0;
    v->ip = 0;
    v->off = 0;
    v->flags = 0;
    v->mpol = 0;
    v->mpol_nodes = 0;
    v->next = p->mm->vmas;
    p->mm->vmas = v;
    return v;
}

int uvm_add(struct proc *p, uint64_t start, uint64_t end, int prot)
{
    return start < end && uvm_new(p, start, end, prot) ? 0 : -1;
}

struct vma *uvm_find(struct proc *p, uint64_t va)
{
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (va >= v->start && va < v->end)
            return v;
    return 0;
}

/* of the regions overlapping [lo, hi), the one that starts lowest */
static struct vma *lowest_overlap(struct proc *p, uint64_t lo, uint64_t hi)
{
    struct vma *o = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start < v->end && v->start < hi && v->end > lo && (!o || v->start < o->start))
            o = v;
    return o;
}

#define MMAP_MIN_ADDR 0x10000           /* (vm.mmap_min_addr) */

/* Where a mapping of len bytes goes (Linux's get_unmapped_area): at the
   hint if that stretch is free, else in the highest gap that fits below
   the mmap base and above the heap. 0: there is none. */
uint64_t uvm_unmapped(struct proc *p, uint64_t len, uint64_t hint)
{
    hint = PAGE_ROUND_UP(hint);
    if (hint >= MMAP_MIN_ADDR && hint < USER_TOP && len <= USER_TOP - hint &&
        !lowest_overlap(p, hint, hint + len))
        return hint;
    uint64_t floor = p->mm->heap ? p->mm->heap->end : 0;
    if (floor < MMAP_MIN_ADDR)
        floor = MMAP_MIN_ADDR;
    uint64_t end = p->mm->mmap_base;
    while (end >= floor && end - floor >= len) {
        struct vma *o = lowest_overlap(p, end - len, end);
        if (!o)
            return end - len;
        end = o->start;
    }
    return 0;
}

/* Map a zeroed page at va if a region allows the access. */
int uvm_fault(struct proc *p, uint64_t va, int write)
{
    struct vma *v = uvm_find(p, va);
    if (!v || v->prot == 0 || (write && !(v->prot & PROT_WRITE)))
        return -1;
    va = PAGE_ROUND_DOWN(va);
    uint64_t e = vm_entry(p->mm->pml4, va);
    if (e & PTE_P) {
        if (!write || (e & PTE_W))
            return 0;                   /* already fine (another thread got here first) */
        if (v->shared) {                /* shared memory is written in place */
            vm_protect(p->mm->pml4, va, PTE_U | PTE_W);
            return 0;
        }
        /* copy on write: a page fork left shared, in a writable region */
        uint64_t old = PTE_ADDR(e);
        if (frame_refs(old) == 1) {
            vm_protect(p->mm->pml4, va, PTE_U | PTE_W);     /* the last sharer keeps it */
            return 0;
        }
        uint64_t npa = frame_alloc();
        if (!npa)
            return -1;
        memcpy(P2V(npa), P2V(old), PAGE_SIZE);
        vm_unmap(p->mm->pml4, va);
        frame_free(old);
        if (vm_map(p->mm->pml4, va, npa, PTE_U | PTE_W) < 0) {
            frame_free(npa);
            return -1;
        }
        return 0;
    }
    uint64_t flags = PTE_U | ((v->prot & PROT_WRITE) ? PTE_W : 0);
    if (v->ip) {
        /* a file's page, from the page cache: a shared mapping uses it
           itself; a private one reads it, and copies it on a write */
        uint64_t index = (va - v->start + v->off) / PAGE_SIZE, fpa = 0;
        if (index * PAGE_SIZE < v->ip->size &&
            fs_page(v->ip, index, &fpa, v->shared && (v->prot & PROT_WRITE)) < 0)
            return -1;
        if (fpa && (v->shared || !write)) {
            if (vm_map(p->mm->pml4, va, fpa, v->shared ? flags : PTE_U) < 0)
                return -1;
            frame_ref(fpa);
            return 0;
        }
        if (fpa) {
            uint64_t npa = frame_alloc();
            if (!npa)
                return -1;
            memcpy(P2V(npa), P2V(fpa), PAGE_SIZE);
            if (vm_map(p->mm->pml4, va, npa, flags) < 0) {
                frame_free(npa);
                return -1;
            }
            return 0;
        }
        /* past the end of the file, or a hole: zeros */
    }
    uint64_t pa = frame_alloc();
    if (!pa)
        return -1;
    if (vm_map(p->mm->pml4, va, pa, flags) < 0) {
        frame_free(pa);
        return -1;
    }
    return 0;
}

/* Another process's memory (ptrace, process_vm_readv): n bytes at va, to or
   from the kernel buffer buf. Pages come in as its own faults would bring
   them. force (ptrace's POKETEXT) writes a private page the region does
   not allow writing, as a copy of its own, read-only still. Returns the
   bytes done, or -1 if none could be. */
long uvm_access(struct proc *t, uint64_t va, void *buf, uint64_t n, int write, int force)
{
    uint64_t done = 0;
    while (done < n) {
        uint64_t a = va + done, page = PAGE_ROUND_DOWN(a);
        uint64_t chunk = PAGE_SIZE - (a - page);
        if (chunk > n - done)
            chunk = n - done;
        struct vma *v = uvm_find(t, a);
        if (!v || a >= USER_TOP)
            break;
        int may_write = (v->prot & PROT_WRITE) != 0;
        if (!force && (v->prot == 0 || (write && !may_write) || (!write && !(v->prot & PROT_READ))))
            break;
        if (write && !may_write && v->shared)
            break;                      /* not even a debugger writes a shared file's text */
        uint64_t e = vm_entry(t->mm->pml4, page);
        if (!(e & PTE_P) || (write && may_write && !(e & PTE_W))) {
            int prot = v->prot;
            v->prot |= PROT_READ;       /* (PROT_NONE pages, for a debugger) */
            int r = uvm_fault(t, a, write && may_write);
            v->prot = prot;
            if (r < 0)
                break;
            e = vm_entry(t->mm->pml4, page);
        }
        uint64_t pa = PTE_ADDR(e);
        if (write && !may_write && (frame_refs(pa) > 1 || v->ip)) {
            uint64_t npa = frame_alloc();   /* the debugger's own copy of the page */
            if (!npa)
                break;
            memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
            vm_unmap(t->mm->pml4, page);
            frame_free(pa);
            if (vm_map(t->mm->pml4, page, npa, e & (PTE_U | PTE_W | PTE_P)) < 0) {
                frame_free(npa);
                break;
            }
            pa = npa;
        }
        if (write)
            memcpy((char *)P2V(pa) + (a - page), (const char *)buf + done, chunk);
        else
            memcpy((char *)buf + done, (const char *)P2V(pa) + (a - page), chunk);
        done += chunk;
    }
    return done ? (long)done : -1;
}

int uvm_range_ok(struct proc *p, uint64_t va, uint64_t n)
{
    if (va >= USER_TOP || n > USER_TOP - va)
        return 0;
    uint64_t end = va + n;
    while (va < end) {
        struct vma *v = uvm_find(p, va);
        if (!v || v->prot == 0)
            return 0;
        va = v->end;
    }
    return 1;
}

/* A NUL-terminated user string of at most max bytes (terminator included). */
int uvm_string_ok(struct proc *p, unsigned long va, uint64_t max)
{
    for (uint64_t i = 0; i < max; i++) {
        if (((va + i) & (PAGE_SIZE - 1)) == 0 || i == 0)
            if (!uvm_range_ok(p, va + i, 1))
                return 0;
        if (*(const char *)(va + i) == 0)
            return 1;
    }
    return 0;
}

/* Remove [lo, hi) from the regions, freeing its pages; splits a region that
   straddles the range. */
int uvm_remove(struct proc *p, uint64_t lo, uint64_t hi)
{
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    struct vma **link = &p->mm->vmas;
    while (*link) {
        struct vma *v = *link;
        if (v->end <= lo || v->start >= hi || v->start == v->end) {   /* the empty heap stays */
            link = &v->next;
            continue;
        }
        if (v->start < lo && v->end > hi) {         /* split in two */
            struct vma *tail = vma_clone(v);
            if (!tail)
                return -1;
            tail->start = hi;
            tail->off = v->off + (hi - v->start);
            v->end = lo;
            v->next = tail;
            link = &tail->next;
        } else if (v->start < lo) {
            v->end = lo;
            link = &v->next;
        } else if (v->end > hi) {
            v->off += hi - v->start;
            v->start = hi;
            link = &v->next;
        } else {
            *link = v->next;
            vma_free(v);
        }
    }
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi; va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi)) {
        uint64_t pa = vm_unmap(p->mm->pml4, va);
        if (pa)
            frame_free(pa);
    }
    return 0;
}

/* split the region containing va (strictly inside it) in two at va */
static int split_at(struct proc *p, uint64_t va)
{
    struct vma *v = uvm_find(p, va);
    if (!v || v->start == va)
        return 0;
    struct vma *tail = vma_clone(v);
    if (!tail)
        return -1;
    tail->start = va;
    tail->off = v->off + (va - v->start);
    v->end = va;
    v->next = tail;
    return 0;
}

/* [lo, hi) as whole regions: those straddling an end split there */
int uvm_split(struct proc *p, uint64_t lo, uint64_t hi)
{
    return split_at(p, lo) < 0 || split_at(p, hi) < 0 ? -1 : 0;
}

/* mseal: is any region meeting [lo, hi) sealed? */
int uvm_sealed(struct proc *p, uint64_t lo, uint64_t hi)
{
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if ((v->flags & VMA_SEALED) && v->start < hi && v->end > lo)
            return 1;
    return 0;
}

static uint64_t pte_flags(int prot)
{
    if (prot == 0)
        return 0;                       /* present, but not for user mode */
    return PTE_U | ((prot & PROT_WRITE) ? PTE_W : 0);
}

/* mprotect: [lo, hi) must lie in regions; they get prot, pages and all */
int uvm_protect(struct proc *p, uint64_t lo, uint64_t hi, int prot)
{
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    for (uint64_t va = lo; va < hi;) {
        struct vma *v = uvm_find(p, va);
        if (!v)
            return -1;
        va = v->end;
    }
    if (split_at(p, lo) < 0 || split_at(p, hi) < 0)
        return -2;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start >= lo && v->end <= hi && v->start < v->end)
            v->prot = prot;
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi; va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi)) {
        uint64_t pa = vm_lookup(p->mm->pml4, va);
        struct vma *v = uvm_find(p, va);
        if (pa && (prot & PROT_WRITE) && frame_refs(pa) > 1 && !v->shared) {
            /* shared (a file's page, or the other side of a fork): copy it first */
            uint64_t npa = frame_alloc();
            if (!npa)
                return -2;
            memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
            vm_unmap(p->mm->pml4, va);
            frame_free(pa);
            if (vm_map(p->mm->pml4, va, npa, pte_flags(prot)) < 0) {
                frame_free(npa);
                return -2;
            }
            continue;
        }
        vm_protect(p->mm->pml4, va, pte_flags(prot));
    }
    return 0;
}

void uvm_free_all(struct proc *p)
{
    uvm_free_list(p->mm->vmas);
    p->mm->vmas = 0;
}

/* fork: the same regions and the same pages. Read-only pages are simply
   shared; writable ones too, but write-protected on both sides, so the
   first write to one copies it (uvm_fault); MAP_SHARED ones stay shared.
   madvise's marks: a DONTFORK region is left out (the heap, which must be
   there, comes empty), a WIPEONFORK one comes empty. */
int uvm_copy(struct proc *dst, struct proc *src)
{
    struct vma **tail = &dst->mm->vmas;
    for (struct vma *v = src->mm->vmas; v; v = v->next) {
        if ((v->flags & VMA_DONTFORK) && v != src->mm->heap)
            continue;
        struct vma *n = vma_clone(v);
        if (!n)
            return -1;
        n->next = 0;
        *tail = n;
        tail = &n->next;
        if (v == src->mm->heap)
            dst->mm->heap = n;
        /* shared memory stays writable on both sides */
        if (v->flags & (VMA_DONTFORK | VMA_WIPEONFORK))
            continue;
        uint64_t flags = v->shared ? pte_flags(v->prot) : pte_flags(v->prot) & ~PTE_W;
        for (uint64_t va = vm_next(src->mm->pml4, v->start, v->end); va < v->end;
             va = vm_next(src->mm->pml4, va + PAGE_SIZE, v->end)) {
            uint64_t pa = vm_lookup(src->mm->pml4, va);
            if (!pa)
                continue;
            if ((v->prot & PROT_WRITE) && !v->shared)
                vm_protect(src->mm->pml4, va, flags);
            if (vm_map(dst->mm->pml4, va, pa, flags) < 0)
                return -1;
            frame_ref(pa);
        }
    }
    return 0;
}

/* ---- pages and address spaces (the page tables stay in here) -------- */

void uvm_init(void)
{
    vm_init();
}

int uvm_space_new(struct mm *m)
{
    m->pml4 = vm_create();
    return m->pml4 ? 0 : -ENOMEM;
}

void uvm_space_free(struct mm *m)
{
    vm_destroy(m->pml4);
}

void uvm_switch(struct mm *m)
{
    vm_switch(m ? m->pml4 : vm_kernel_pml4());
}

void uvm_leave(void)
{
    if (this_cpu->cr3 != vm_kernel_pml4())
        vm_switch(vm_kernel_pml4());
}

uint64_t uvm_lookup(struct proc *p, uint64_t va)
{
    return vm_lookup(p->mm->pml4, va);
}

uint64_t uvm_resident(struct proc *p, uint64_t lo, uint64_t hi)
{
    uint64_t n = 0;
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi;
         va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi))
        n++;
    return n;
}

void uvm_discard(struct proc *p, uint64_t lo, uint64_t hi)
{
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi;
         va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi)) {
        uint64_t pa = vm_unmap(p->mm->pml4, va);
        if (pa)
            frame_free(pa);
    }
}

int uvm_install(struct proc *p, uint64_t va, uint64_t pa, int write)
{
    uint64_t old = vm_unmap(p->mm->pml4, va);
    if (old)
        frame_free(old);
    return vm_map(p->mm->pml4, va, pa, PTE_U | (write ? PTE_W : 0)) < 0 ? -ENOMEM : 0;
}

int uvm_move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len)
{
    for (uint64_t off = vm_next(p->mm->pml4, from, from + len) - from; off < len;
         off = vm_next(p->mm->pml4, from + off + PAGE_SIZE, from + len) - from) {
        uint64_t e = vm_entry(p->mm->pml4, from + off);
        if (!(e & PTE_P))
            continue;
        uint64_t pa = vm_unmap(p->mm->pml4, from + off);
        if (vm_map(p->mm->pml4, to + off, pa, e & (PTE_U | PTE_W | PTE_NX)) < 0) {
            frame_free(pa);
            return -ENOMEM;
        }
    }
    return 0;
}
