/* Rainyday: a process's regions (struct vma): the ELF segments, the heap, the
 * stack, and each mmap. Every valid user address lies in one. A user
 * pointer handed to a system call is valid when its whole range lies in
 * regions (uvm_range_ok). This part is the list itself, with or without
 * an MMU; what is in memory behind a region is the MMU unit's (mm/uvm.c)
 * or the no-MMU unit's.
 */
#include "../proc.h"
#include "../mm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../fs.h"

/* a copy of v's description (not its pages): the file is held again */
struct vma *vma_clone(struct vma *v)
{
    struct vma *n = kmalloc(sizeof *n);
    if (!n)
        return 0;
    *n = *v;
    if (n->ip)
        inode_hold(n->ip);
    return n;
}

/* [lo, hi) in order and in the user half: a second line behind the
   system calls' user_range (ticket 0019); a range that wrapped or ran
   past the end would make the walks below act far outside it */
static int range_sane(uint64_t lo, uint64_t hi)
{
    return lo <= hi && hi <= USER_TOP;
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

static int map_full(struct proc *p)
{
    int n = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (++n >= MAX_MAP_COUNT)
            return 1;
    return 0;
}

struct vma *uvm_new(struct proc *p, uint64_t start, uint64_t end, int prot)
{
    if (map_full(p))
        return 0;                       /* (ENOMEM, as Linux) */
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

/* a plain region: private, anonymous, no marks or policy, not the heap */
static int plain(struct proc *p, struct vma *v)
{
    return !v->ip && !v->shared && !v->flags && !v->mpol && v != p->mm->heap;
}

static void unlink_vma(struct proc *p, struct vma *v)
{
    for (struct vma **l = &p->mm->vmas; *l; l = &(*l)->next)
        if (*l == v) {
            *l = v->next;
            return;
        }
}

/* v, just made: joined with a neighbour like it on either side, as
   Linux's vma_merge does. musl's malloc maps a page or a few at a time,
   one below the other; unmerged, a program with a big heap has tens of
   thousands of regions, and placing each new mapping walks them (found
   with update-mime-database: minutes for what takes Linux a second). */
void uvm_merge(struct proc *p, struct vma *v)
{
    if (!plain(p, v))
        return;
    struct vma *left = 0, *right = 0;
    for (struct vma *w = p->mm->vmas; w; w = w->next)
        if (w != v && plain(p, w) && w->prot == v->prot) {
            if (w->end == v->start)
                left = w;
            else if (w->start == v->end)
                right = w;
        }
    if (left) {
        left->end = v->end;
        unlink_vma(p, v);
        kfree(v);
        v = left;
    }
    if (right) {
        v->end = right->end;
        unlink_vma(p, right);
        kfree(right);
    }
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

/* (start, end) pairs, by start: a heap sort (no recursion, no extra room) */
static void sift(uint64_t *r, int i, int n)
{
    for (;;) {
        int c = 2 * i + 1;
        if (c >= n)
            return;
        if (c + 1 < n && r[2 * (c + 1)] > r[2 * c])
            c++;
        if (r[2 * c] <= r[2 * i])
            return;
        uint64_t s0 = r[2 * i], s1 = r[2 * i + 1];
        r[2 * i] = r[2 * c];
        r[2 * i + 1] = r[2 * c + 1];
        r[2 * c] = s0;
        r[2 * c + 1] = s1;
        i = c;
    }
}

static void sort_ranges(uint64_t *r, int n)
{
    for (int i = n / 2 - 1; i >= 0; i--)
        sift(r, i, n);
    for (int m = n - 1; m > 0; m--) {
        uint64_t s0 = r[0], s1 = r[1];
        r[0] = r[2 * m];
        r[1] = r[2 * m + 1];
        r[2 * m] = s0;
        r[2 * m + 1] = s1;
        sift(r, 0, m);
    }
}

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
    uint64_t top = p->mm->mmap_base;
    if (top < floor || top - floor < len)
        return 0;
    /* The regions in [floor, top), sorted by start, then the gaps between
       them from the top down: once over the list and a sort, where trying
       below each region in turn walked the whole list at every step (a
       desktop program's ~400 regions made each small mmap milliseconds) */
    int n = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start < v->end && v->start < top && v->end > floor)
            n++;
    if (n == 0)
        return top - len;
    uint64_t *r = kmalloc((size_t)n * 2 * sizeof *r);
    if (!r) {                           /* (no memory for the list: the slow way) */
        uint64_t end = top;
        while (end >= floor && end - floor >= len) {
            struct vma *o = lowest_overlap(p, end - len, end);
            if (!o)
                return end - len;
            end = o->start;
        }
        return 0;
    }
    int k = 0;
    for (struct vma *v = p->mm->vmas; v && k < n; v = v->next)
        if (v->start < v->end && v->start < top && v->end > floor) {
            r[2 * k] = v->start;
            r[2 * k + 1] = v->end;
            k++;
        }
    sort_ranges(r, k);
    uint64_t end = top, found = 0;
    for (int i = k - 1; i >= 0; i--) {      /* the gap [r[i].end, end) above region i */
        uint64_t lo = r[2 * i + 1] > floor ? r[2 * i + 1] : floor;
        if (lo < end && end - lo >= len) {
            found = end - len;
            break;
        }
        if (r[2 * i] < end)
            end = r[2 * i];
        if (end <= floor)
            break;
    }
    if (!found && end > floor && end - floor >= len)
        found = end - len;              /* (the gap below the lowest region) */
    kfree(r);
    return found;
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

/* A user string copied to dst, reading each byte once: at most max bytes
   with the terminator. Returns its length (without the terminator), or
   -1: not in the process's memory, or no terminator within max. Use this,
   not uvm_string_ok and the string in place: another thread can change a
   string between a check and a later read (ticket 0020). */
long uvm_strncpy(struct proc *p, char *dst, unsigned long va, uint64_t max)
{
    for (uint64_t i = 0; i < max; i++) {
        if (i == 0 || ((va + i) & (PAGE_SIZE - 1)) == 0)
            if (!uvm_range_ok(p, va + i, 1))
                return -1;
        char c = *(const volatile char *)(unsigned long)(va + i);
        dst[i] = c;
        if (c == 0)
            return (long)i;
    }
    return -1;
}

/* A NUL-terminated user string of at most max bytes (terminator included). */
int uvm_string_ok(struct proc *p, unsigned long va, uint64_t max)
{
    for (uint64_t i = 0; i < max; i++) {
        if (((va + i) & (PAGE_SIZE - 1)) == 0 || i == 0)
            if (!uvm_range_ok(p, va + i, 1))
                return 0;
        if (*(const char *)(unsigned long)(va + i) == 0)
            return 1;
    }
    return 0;
}

/* Remove [lo, hi) from the regions, freeing its pages; splits a region that
   straddles the range. */
int uvm_remove(struct proc *p, uint64_t lo, uint64_t hi)
{
    if (!range_sane(lo, hi))
        return -1;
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
            struct vma *tail = map_full(p) ? 0 : vma_clone(v);   /* (the only region touched: nothing done yet) */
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
    uvm_discard(p, lo, hi);
    return 0;
}

/* split the region containing va (strictly inside it) in two at va */
static int split_at(struct proc *p, uint64_t va)
{
    struct vma *v = uvm_find(p, va);
    if (!v || v->start == va)
        return 0;
    if (map_full(p))
        return -1;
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
    if (!range_sane(lo, hi))
        return -1;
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

/* mprotect: [lo, hi) must lie in regions; they get prot, pages and all */
int uvm_protect(struct proc *p, uint64_t lo, uint64_t hi, int prot)
{
    if (!range_sane(lo, hi))
        return -1;
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    for (uint64_t va = lo; va < hi;) {
        struct vma *v = uvm_find(p, va);
        if (!v)
            return -1;
        if (((prot & PROT_WRITE) && (v->flags & VMA_NOWRITE)) ||
            ((prot & PROT_EXEC) && (v->flags & VMA_NOEXEC)))
            return -3;                  /* (the file's mode, mount or seals say no) */
        va = v->end;
    }
    if (split_at(p, lo) < 0 || split_at(p, hi) < 0)
        return -2;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->start >= lo && v->end <= hi && v->start < v->end)
            v->prot = prot;
    return uvm_protect_pages(p, lo, hi, prot);
}

/* F_SEAL_WRITE: refused while a shared mapping could still write the file */
int uvm_mapped_writable(struct inode *ip)
{
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
            continue;
        for (struct vma *v = q->mm->vmas; v; v = v->next)
            if (v->ip == ip && v->shared && !(v->flags & VMA_NOWRITE))
                return 1;               /* (writable now, or mprotect could make it so) */
    }
    return 0;
}

void uvm_free_all(struct proc *p)
{
    uvm_free_list(p->mm->vmas);
    p->mm->vmas = 0;
}
