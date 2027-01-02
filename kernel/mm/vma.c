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
#include "../uaccess.h"
#include "../cred.h"
#include "../panic.h"
#include "../kprintf.h"

/* ---- the tree (ticket 0045) ----
   The list is in no order and walked by much code; the same regions are
   also in an AVL tree keyed by start, so finding the region at an address,
   a region's neighbours, or the regions meeting a range is a walk down
   the tree, not along the list: a process may have 65,530 regions, and
   every mm call walked them all under the big lock (splitting one region
   page by page to the limit took 16 minutes). Starts are unique: regions
   do not overlap, and the one empty region (the heap before brk) is not
   in the tree. A region whose start changes is taken out and put back.
   Depth is at most 1.44 log2(65530) + 1, about 24: the recursion below is
   bounded by that. */

static int th(const struct vma *v)
{
    return v ? v->th : 0;
}

static void fix_height(struct vma *v)
{
    int l = th(v->tl), r = th(v->tr);
    v->th = (l > r ? l : r) + 1;
}

static struct vma *rot_right(struct vma *y)
{
    struct vma *x = y->tl;
    y->tl = x->tr;
    x->tr = y;
    fix_height(y);
    fix_height(x);
    return x;
}

static struct vma *rot_left(struct vma *x)
{
    struct vma *y = x->tr;
    x->tr = y->tl;
    y->tl = x;
    fix_height(x);
    fix_height(y);
    return y;
}

static struct vma *balance(struct vma *n)
{
    fix_height(n);
    int b = th(n->tl) - th(n->tr);
    if (b > 1) {
        if (th(n->tl->tl) < th(n->tl->tr))
            n->tl = rot_left(n->tl);
        return rot_right(n);
    }
    if (b < -1) {
        if (th(n->tr->tr) < th(n->tr->tl))
            n->tr = rot_right(n->tr);
        return rot_left(n);
    }
    return n;
}

static struct vma *tree_ins(struct vma *n, struct vma *v)
{
    if (!n) {
        v->tl = v->tr = 0;
        v->th = 1;
        return v;
    }
    if (v->start < n->start)
        n->tl = tree_ins(n->tl, v);
    else
        n->tr = tree_ins(n->tr, v);
    return balance(n);
}

static struct vma *tree_del_min(struct vma *n, struct vma **min)
{
    if (!n->tl) {
        *min = n;
        return n->tr;
    }
    n->tl = tree_del_min(n->tl, min);
    return balance(n);
}

static struct vma *tree_del(struct vma *n, struct vma *v)
{
    if (!n)
        return 0;
    if (n == v) {
        if (!n->tl)
            return n->tr;
        if (!n->tr)
            return n->tl;
        struct vma *m;
        struct vma *r = tree_del_min(n->tr, &m);
        m->tr = r;
        m->tl = n->tl;
        return balance(m);
    }
    if (v->start < n->start)
        n->tl = tree_del(n->tl, v);
    else
        n->tr = tree_del(n->tr, v);
    return balance(n);
}

/* v in the tree when it has pages' worth of addresses, out when not */
static void tree_sync(struct mm *m, struct vma *v)
{
    int want = v->start < v->end;
    if (want == v->in_tree)
        return;
    if (want)
        m->root = tree_ins(m->root, v);
    else
        m->root = tree_del(m->root, v);
    v->in_tree = want;
}

/* v's start is about to change: out of the tree (tree_sync puts it back) */
static void tree_out(struct mm *m, struct vma *v)
{
    if (v->in_tree) {
        m->root = tree_del(m->root, v);
        v->in_tree = 0;
    }
}

/* the region with the highest start at or below va (in the tree), or 0 */
static struct vma *at_or_below(struct mm *m, uint64_t va)
{
    struct vma *best = 0;
    for (struct vma *n = m->root; n;)
        if (n->start <= va) {
            best = n;
            n = n->tr;
        } else {
            n = n->tl;
        }
    return best;
}

/* the region with the lowest start above va, or 0 */
static struct vma *above(struct mm *m, uint64_t va)
{
    struct vma *best = 0;
    for (struct vma *n = m->root; n;)
        if (n->start > va) {
            best = n;
            n = n->tl;
        } else {
            n = n->tr;
        }
    return best;
}

/* vma.check=1 on the command line: after each change, the list and the
   tree agree (the count, every region with addresses in the tree and no
   other, starts ascending and regions apart, heights and balance right);
   a disagreement panics. For tests: each check walks everything. */
int vma_check;

/* in order: each region starts at or past the end of the one before (*last) */
static int check_tree(struct vma *n, uint64_t *last, uint64_t *count)
{
    if (!n)
        return 0;
    int l = check_tree(n->tl, last, count);
    if (l < 0 || !n->in_tree || n->start >= n->end || n->start < *last)
        return -1;
    *last = n->end;
    (*count)++;
    int r = check_tree(n->tr, last, count);
    if (r < 0 || n->th != (l > r ? l : r) + 1 || l - r > 1 || r - l > 1)
        return -1;
    return n->th;
}

/* m's regions as they must be: 0, or what is wrong (and *bad the region).
   The list and the tree agree (count, tree marks, back links); in the
   tree, starts ascend and regions are apart; each region page-aligned, in
   the user half; the heap in the list; settled (the invariants unit's, at
   each return to user mode: invariants.c): empty only if it is the heap
   (in between, a new heap is empty before it is mm->heap). */
const char *vma_audit(struct mm *m, struct vma **bad, int settled)
{
    uint64_t in_list = 0, filled = 0, in_tree = 0, last = 0;
    struct vma *prev = 0;
    int heap_seen = 0;
    *bad = 0;
    for (struct vma *v = m->vmas; v; prev = v, v = v->next) {
        *bad = v;
        if (++in_list > (uint64_t)m->nvmas)
            return "the list is longer than its count (a loop?)";
        if (v->prev != prev || v->in_tree != (v->start < v->end))
            return "the list (a back link or tree mark) is wrong";
        if ((v->start | v->end) & (PAGE_SIZE - 1) || v->start > v->end || v->end > USER_TOP)
            return "a region not page-aligned in the user half";
        if (settled && v->start == v->end && v != m->heap)
            return "an empty region that is not the heap";
        heap_seen |= v == m->heap;
        filled += v->in_tree;
    }
    *bad = 0;
    if (in_list != (uint64_t)m->nvmas || check_tree(m->root, &last, &in_tree) < 0 || in_tree != filled)
        return "the list and the tree disagree";
    if (settled && m->heap && !heap_seen)
        return "the heap is not one of the regions (freed?)";
    return 0;
}

static void verify(struct mm *m, const char *where)
{
    if (!vma_check)
        return;
    struct vma *v;
    const char *why = vma_audit(m, &v, 0);
    if (why) {
        if (v)
            kprintf("vma.check: %s: region %#lx-%#lx\n", where, (unsigned long)v->start, (unsigned long)v->end);
        else
            kprintf("vma.check: %s: %d regions\n", where, m->nvmas);
        panic(why);
    }
}

/* v into the list (at its head) and the tree */
static void vma_link(struct mm *m, struct vma *v)
{
    v->prev = 0;
    v->next = m->vmas;
    if (m->vmas)
        m->vmas->prev = v;
    m->vmas = v;
    m->nvmas++;
    v->in_tree = 0;
    tree_sync(m, v);
}

/* the list built by hand (fork's copy): its back links, count and tree */
void uvm_index(struct mm *m)
{
    m->root = 0;
    m->nvmas = 0;
    struct vma *prev = 0;
    for (struct vma *v = m->vmas; v; prev = v, v = v->next) {
        v->prev = prev;
        v->in_tree = 0;
        tree_sync(m, v);
        m->nvmas++;
    }
    verify(m, "uvm_index");
}

/* a copy of v's description (not its pages): the file is held again */
struct vma *vma_clone(struct vma *v)
{
    struct vma *n = kmalloc(sizeof *n);
    if (!n)
        return 0;
    *n = *v;
    if (n->ip)
        inode_hold(n->ip);
    if (n->file)
        file_dup(n->file);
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
    if (v->file)
        file_put(v->file);              /* (the last mapping of a device gone: it may be released now) */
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

int max_map_count = MAX_MAP_COUNT;

static int map_full(struct proc *p)
{
    return p->mm->nvmas >= max_map_count;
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
    v->file = 0;
    v->off = 0;
    v->flags = p->mm->lock_future ? VMA_LOCKED : 0;     /* (mlockall(MCL_FUTURE)) */
    v->mpol = 0;
    v->mpol_nodes = 0;
    vma_link(p->mm, v);
    verify(p->mm, "uvm_new");
    return v;
}

/* a plain region: private, anonymous, no marks or policy, not the heap */
static int plain(struct proc *p, struct vma *v)
{
    return !v->ip && !v->shared && !v->flags && !v->mpol && v != p->mm->heap;
}

static void unlink_vma(struct proc *p, struct vma *v)
{
    struct mm *m = p->mm;
    tree_out(m, v);
    if (v->prev)
        v->prev->next = v->next;
    else
        m->vmas = v->next;
    if (v->next)
        v->next->prev = v->prev;
    m->nvmas--;
}

/* a region's end changed in place (brk, mremap growing): in the tree or
   out of it as it is empty or not */
void uvm_resized(struct proc *p, struct vma *v)
{
    tree_sync(p->mm, v);
    verify(p->mm, "uvm_resized");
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
    struct vma *left = v->start ? uvm_find(p, v->start - 1) : 0, *right = uvm_find(p, v->end);
    if (left && (left == v || left->end != v->start || !plain(p, left) || left->prot != v->prot))
        left = 0;
    if (right && (right == v || right->start != v->end || !plain(p, right) || right->prot != v->prot))
        right = 0;
    if (left) {
        unlink_vma(p, v);
        left->end = v->end;             /* (its start, its place in the tree, stay) */
        kfree(v);
        v = left;
    }
    if (right) {
        v->end = right->end;
        unlink_vma(p, right);
        kfree(right);
    }
    verify(p->mm, "uvm_merge");
}

int uvm_add(struct proc *p, uint64_t start, uint64_t end, int prot)
{
    return start < end && uvm_new(p, start, end, prot) ? 0 : -1;
}

uint64_t uvm_mapped(struct proc *p, uint64_t lo, uint64_t hi, int data)
{
    uint64_t n = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next) {
        if (data && (v->shared || !(v->prot & PROT_WRITE)))
            continue;
        uint64_t a = v->start > lo ? v->start : lo, b = v->end < hi ? v->end : hi;
        if (a < b)
            n += b - a;
    }
    return n;
}

int uvm_may_grow(struct proc *p, uint64_t n, int data)
{
    uint64_t as = p->rlim[9].cur, dl = p->rlim[2].cur;
    if (as != ~0ULL && (n > as || uvm_mapped(p, 0, USER_TOP, 0) > as - n))
        return 0;
    if (data && dl != ~0ULL && (n > dl || uvm_mapped(p, 0, USER_TOP, 1) > dl - n))
        return 0;
    return 1;
}

/* MAP_GROWSDOWN (Linux's expand_downwards): a fault below such a region,
   none under it, takes it down to that page, while it stays within
   RLIMIT_STACK and 256 pages (stack_guard_gap) above the region below, if
   that one is usable and not a stack itself; 1: it did */
int uvm_grow_down(struct proc *p, uint64_t va)
{
    struct vma *v = above(p->mm, va);
    uint64_t lo = PAGE_ROUND_DOWN(va);
    if (!v || !(v->flags & VMA_GROWSDOWN) || v->ip || v->shared || lo >= v->start)
        return 0;
    uint64_t lim = p->rlim[3].cur;      /* RLIMIT_STACK */
    if (lim != ~0ULL && v->end - lo > lim)
        return 0;
    struct vma *b = at_or_below(p->mm, lo);
    if (b && b->end > lo)
        return 0;
    if (b && b->prot && !(b->flags & VMA_GROWSDOWN) && lo - b->end < 256 * PAGE_SIZE)
        return 0;
    if (!uvm_may_grow(p, v->start - lo, (v->prot & PROT_WRITE) != 0))
        return 0;
    v->start = lo;                      /* (the tree's order holds: nothing lies between) */
    uvm_resized(p, v);
    return 1;
}

struct vma *uvm_find(struct proc *p, uint64_t va)
{
    struct vma *v = at_or_below(p->mm, va);
    return v && va < v->end ? v : 0;
}

/* of the regions overlapping [lo, hi), the one that starts lowest */
static struct vma *lowest_overlap(struct proc *p, uint64_t lo, uint64_t hi)
{
    if (lo >= hi)
        return 0;
    struct vma *v = at_or_below(p->mm, lo);
    if (v && v->end > lo)
        return v;
    v = above(p->mm, lo);
    return v && v->start < hi ? v : 0;
}

/* any region (not the empty heap) meeting [lo, hi)? */
struct vma *uvm_overlap(struct proc *p, uint64_t lo, uint64_t hi)
{
    return lowest_overlap(p, lo, hi);
}

int uvm_low_ok(uint64_t addr)
{
    return addr >= MMAP_MIN_ADDR || capable(CAP_SYS_RAWIO);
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
    return uvm_unmapped_in(p, len, 0, floor < MMAP_MIN_ADDR ? MMAP_MIN_ADDR : floor, p->mm->mmap_base);
}

/* the same within [floor, top), a hint only there (MAP_32BIT: 1..2 GiB, 0201) */
uint64_t uvm_unmapped_in(struct proc *p, uint64_t len, uint64_t hint, uint64_t floor, uint64_t top)
{
    hint = PAGE_ROUND_UP(hint);
    if (hint && hint >= MMAP_MIN_ADDR && hint >= floor && hint < top && len <= top - hint &&
        !lowest_overlap(p, hint, hint + len))
        return hint;
    if (top < floor || top - floor < len)
        return 0;
    /* the gaps from the top down, region by region through the tree
       (ticket 0045: no walk over the list, no copy of it) */
    struct mm *m = p->mm;
    uint64_t end = top;
    for (struct vma *v = at_or_below(m, top - 1); v; v = v->start ? at_or_below(m, v->start - 1) : 0) {
        if (v->end <= floor)
            break;
        if (v->end < end && end - v->end >= len)
            return end - len;           /* the gap [v->end, end) above it */
        if (v->start < end)
            end = v->start;
        if (end <= floor)
            return 0;
    }
    return end - floor >= len ? end - len : 0;   /* (the gap above the floor) */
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
   -EFAULT: not in the process's memory, -ENAMETOOLONG: no terminator
   within max (callers that test < 0 see both as before). Use this,
   not a check and the string in place: another thread can change a
   string between a check and a later read (ticket 0020). Only the
   calling process's memory is reachable (every caller's): through
   strncpy_from_user (ticket 0024). */
long uvm_strncpy(struct proc *p, char *dst, unsigned long va, uint64_t max)
{
    if (p != current)
        return -EFAULT;
    return strncpy_from_user(dst, va, max);
}

/* Remove [lo, hi) from the regions, freeing its pages; splits a region that
   straddles the range. */
int uvm_remove(struct proc *p, uint64_t lo, uint64_t hi)
{
    if (!range_sane(lo, hi))
        return -1;
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    struct vma *v;                      /* (the empty heap meets nothing: it stays) */
    while ((v = lowest_overlap(p, lo, hi))) {
        /* what is freed: the part this region had of the range, nothing more (without an
           MMU, freeing "what no region covers" freed the kernel's and others' memory: 0032) */
        uint64_t a = v->start > lo ? v->start : lo, b = v->end < hi ? v->end : hi;
        if (v->start < lo && v->end > hi) {         /* split in two */
            struct vma *tail = map_full(p) ? 0 : vma_clone(v);   /* (the only region touched: nothing done yet) */
            if (!tail)
                return -1;
            tail->start = hi;
            tail->off = v->off + (hi - v->start);
            v->end = lo;
            vma_link(p->mm, tail);
        } else if (v->start < lo) {
            v->end = lo;
        } else if (v->end > hi) {
            tree_out(p->mm, v);
            v->off += hi - v->start;
            v->start = hi;
            tree_sync(p->mm, v);
        } else if (v == p->mm->heap) {
            /* the heap stays as an empty region (brk's base), out of the
               tree: freed, mm->heap would dangle and brk use freed memory */
            v->end = v->start;
            tree_sync(p->mm, v);
        } else {
            unlink_vma(p, v);
            vma_free(v);
        }
        uvm_discard(p, a, b);
    }
    verify(p->mm, "uvm_remove");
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
    vma_link(p->mm, tail);
    verify(p->mm, "split_at");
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
    if (!range_sane(lo, hi))
        return 0;
    for (struct vma *v = lowest_overlap(p, lo, hi); v; v = lowest_overlap(p, v->end, hi))
        if (v->flags & VMA_SEALED)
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
    for (uint64_t va = lo; va < hi;) {  /* (whole regions now, checked above) */
        struct vma *v = uvm_find(p, va);
        if (!v)
            break;
        v->prot = prot;
        va = v->end;
    }
    int r = uvm_protect_pages(p, lo, hi, prot);
    /* joined again with neighbours like them, as Linux's mprotect does: a
       region split and then protected back is one again (else a later
       mremap of it is EFAULT, as across regions, where Linux's works) */
    for (uint64_t va = lo; va < hi;) {
        struct vma *v = uvm_find(p, va);
        if (!v)
            break;
        uint64_t s0, e0;
        do {                            /* (one neighbour each side a time: until none joins) */
            s0 = v->start, e0 = v->end;
            uvm_merge(p, v);
            v = uvm_find(p, va);
        } while (v && (v->start != s0 || v->end != e0));
        va = v ? v->end : hi;
    }
    return r;
}

/* F_SEAL_WRITE: refused while a shared mapping could still write the file */
int uvm_mapped_writable(struct inode *ip)
{
    for (int i = 0; i < proc_hi; i++) {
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
    p->mm->root = 0;
    p->mm->nvmas = 0;
}
