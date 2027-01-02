/* Rainyday: a process's memory with an MMU: pages are filled in on first
 * touch by the page-fault handler (uvm_fault), except where the ELF loader
 * copies file bytes in up front; fork shares pages copy-on-write. The
 * kernel dereferences a valid user pointer directly and takes the same
 * faults. The regions themselves are mm/vma.c's.
 */
#include "../proc.h"
#include "../mm.h"
#include "../kprintf.h"
#include "vm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../fs.h"
#include "../memcg.h"
#include "swap.h"

/* the region at va, unchanged since was: a fault that slept (a file's page
   read from disk) finds out whether munmap, mprotect or mremap from another
   thread changed it meanwhile (ticket 0023) */
/* swap entries in page tables (mm/swap.c): an arch that keeps them
   defines these; without, these defaults refuse them and swapon says so */
__attribute__((weak)) int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val)
{ (void)pml4; (void)va; return val ? -1 : 0; }
__attribute__((weak)) uint64_t vm_get_soft(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; return 0; }
__attribute__((weak)) uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end)
{ (void)pml4; (void)va; return end; }
__attribute__((weak)) int vm_young(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; return 0; }
__attribute__((weak)) void vm_used(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; }
int vm_soft_ok;                         /* set at uvm_init: the arch's vm_set_soft keeps a value */

static int same_region(struct proc *p, uint64_t va, const struct vma *v, const struct vma *was)
{
    return uvm_find(p, va) == v && v->start == was->start && v->end == was->end &&
           v->prot == was->prot && v->shared == was->shared && v->ip == was->ip &&
           v->off == was->off && v->flags == was->flags;
}

static int fault(struct proc *p, uint64_t va, int write, int force);

/* The zero page (ticket 0107): a read fault on private anonymous memory
   maps this one zeroed frame, read-only, as Linux's ZERO_PAGE; the first
   write copies it as any shared page (copy on write: shared_frame, as the
   kernel keeps a reference of its own, so it is never the last sharer and
   never freed). Only for private anonymous regions: a shared region is
   written in place, and a file's pages are the file's. What writes into a
   page without a write fault (elf.c's copy_out, a debugger) goes through
   uvm_access, which copies a shared frame first. Its users count in its
   32-bit, saturating refs. */
static uint64_t zero_pa;

/* zerowatch (a boot parameter, ticket 0109): at each entry from user mode
   and each return to it, is the zero page still zero? The first time it
   is not, who was running, and where (entry: its user mode since its last
   return wrote it; return: the kernel did, in that syscall or trap) is
   said, with the first bytes; then it is zeroed again and watched on */

void zero_watch(const char *where, long nr)
{
    if (!zero_pa)
        return;
    const uint64_t *z = P2V(zero_pa);
    uint64_t any = 0;
    for (int i = 0; i < (int)(PAGE_SIZE / 8); i++)
        any |= z[i];
    if (!any)
        return;
    int first = 0;
    while (first < (int)(PAGE_SIZE / 8) && !z[first])
        first++;
    struct proc *p = current;
    static int said;
    if (said++ < 8)
        kprintf("zerowatch: the zero page written, seen at %s of pid %d (%s), call %ld; first word %d: %016llx\n",
                where, p ? p->pid : 0, p ? p->name : "-", nr, first, (unsigned long long)z[first]);
    memset((void *)z, 0, PAGE_SIZE);
}

static uint64_t zero_page(void)
{
    if (!zero_pa) {
        frame_kept = zero_pa = frame_alloc();   /* (kept for good: its one reference is the kernel's) */
        if (colour_mask && zero_pa)
            vm_code_written(zero_pa, PAGE_SIZE);    /* (out of the cache: mapped at any colour, as nobody writes it) */
    }
    return zero_pa;
}

/* a page someone else maps too (a file's cache, the other side of a fork):
   written, it is copied first. A device's users (frame_pin: DMA) are not
   someone else: copying would leave the device the old page (ticket 0056) */
static int shared_frame(uint64_t pa)
{
    return frame_refs(pa) - frame_pins(pa) > 1;
}

/* a zeroed page for p's own memory at va, counted in its cgroup; 0: none left, or
   the cgroup at its limit (the oom_kill() to follow knows which) */
static uint64_t user_frame(struct proc *p, uint64_t va)
{
    uint64_t pa = frame_alloc_user(va);
    if (!pa) {
        if (current)
            memcg_forget(current);
        return 0;
    }
    if (memcg_charge(p, pa, 1, MEMCG_ANON, MEMCG_WAIT) < 0) {
        frame_free(pa);
        return 0;
    }
    return pa;
}

/* Map a zeroed page at va if a region allows the access. */
void ustack_check(struct proc *p)
{
    (void)p;                            /* (a guard page faults instead) */
}

int uvm_fault(struct proc *p, uint64_t va, int write)
{
    return fault(p, va, write, 0);
}

/* a region's pages run as code only if it says PROT_EXEC (ticket 0061;
   vm_map drops the bit on a CPU without NX) */
static uint64_t nx(const struct vma *v)
{
    return (v->prot & PROT_EXEC) ? 0 : PTE_NX;
}

uint64_t uvm_page_flags(const struct vma *v)
{
    return (v->prot ? PTE_U : 0) | ((v->prot & PROT_WRITE) ? PTE_W : 0) | nx(v);
}

/* ---- transparent huge pages (ticket 0107) ----
   A write fault on private anonymous memory takes a whole 2 MiB page when
   the aligned 2 MiB around it lies in the region, none of it is mapped
   yet and a whole free block is there (pmm's pool); a read fault maps the
   zero page over the 2 MiB's unmapped pages at once. thp_enabled:
   /sys/kernel/mm/transparent_hugepage/enabled (2 always, 1 madvise: only
   regions advised MADV_HUGEPAGE, 0 never); prctl(PR_SET_THP_DISABLE) and
   MADV_NOHUGEPAGE turn it off. */
int thp_enabled = 2;
uint64_t thp_faults, thp_fallbacks;     /* (vmstat's thp_fault_alloc, thp_fault_fallback) */

static int thp_ok(struct proc *p, struct vma *v, uint64_t base)
{
    if (v->ip || v->shared || (v->flags & (VMA_IO | VMA_NOHUGE)) || p->thp_disable)
        return 0;
    if (!(v->prot & PROT_WRITE) || !(v->prot & PROT_READ))
        return 0;
    if (thp_enabled == 0 || (thp_enabled == 1 && !(v->flags & VMA_HUGE)))
        return 0;
    return base >= v->start && base + HUGE_SIZE <= v->end;
}

/* 0: a huge page mapped; 1: not (4 KiB as usual) */
static int huge_fault(struct proc *p, struct vma *v, uint64_t va)
{
    uint64_t base = va & ~(HUGE_SIZE - 1);
    if (!thp_ok(p, v, base) || vm_next(p->mm->pml4, base, base + HUGE_SIZE) != base + HUGE_SIZE)
        return 1;
    uint64_t pa = frame_alloc_huge();
    if (!pa) {
        thp_fallbacks++;
        return 1;
    }
    if (memcg_charge(p, pa, HUGE_SIZE / PAGE_SIZE, MEMCG_ANON, MEMCG_TRY) < 0) {
        frames_free_huge(pa);           /* (4 KiB pages up to the cgroup's limit) */
        thp_fallbacks++;
        return 1;
    }
    if (vm_map_huge(p->mm->pml4, base, pa, PTE_U | PTE_W | nx(v)) < 0) {
        for (uint64_t k = 0; k < HUGE_SIZE; k += PAGE_SIZE)
            frame_free(pa + k);
        thp_fallbacks++;
        return 1;
    }
    thp_faults++;
    return 0;
}

/* a huge page for a write whose zero page was just taken away; where there is
   none, a 4 KiB one at once: an instruction that reads the page before it
   writes it (a memset by overlapping copies: s390x's MVC) would have the
   zero page mapped again by its read, and so on for ever */
static void huge_or_page(struct proc *p, struct vma *v, uint64_t va)
{
    if (huge_fault(p, v, va) == 0)
        return;
    uint64_t pa = frame_alloc_user(va); /* (none: the access faults again, and is told) */
    if (pa && vm_map(p->mm->pml4, va, pa, PTE_U | PTE_W | nx(v)) < 0)
        frame_free(pa);
}

/* a write to the zero page where the 2 MiB around holds nothing else (read
   first, zero_around's): the zero pages taken away and a huge page made
   instead (Linux's huge zero page, written). 1: not so (copy the one page,
   as usual); 0: done */
static int huge_from_zero(struct proc *p, struct vma *v, uint64_t va)
{
    uint64_t base = va & ~(HUGE_SIZE - 1), pml4 = p->mm->pml4;
    if (!thp_ok(p, v, base) || !frames_huge_free())
        return 1;
    for (uint64_t a = vm_next(pml4, base, base + HUGE_SIZE); a < base + HUGE_SIZE;
         a = vm_next(pml4, a + PAGE_SIZE, base + HUGE_SIZE))
        if (PTE_ADDR(vm_entry(pml4, a)) != zero_pa)
            return 1;
    tlb_defer_begin();
    for (uint64_t a = vm_next(pml4, base, base + HUGE_SIZE); a < base + HUGE_SIZE;
         a = vm_next(pml4, a + PAGE_SIZE, base + HUGE_SIZE))
        frame_free_flushed(vm_unmap(pml4, a));
    tlb_defer_end();
    huge_or_page(p, v, va);
    return 0;
}

/* the huge zero page: 2 MiB of zeros, made on first use and kept (the
   kernel's own reference on each frame: a write always copies), mapped
   read-only by one entry on a read fault where a huge page could go, as
   Linux's huge zero page; the first write makes a huge page of its own */
static uint64_t hzero_pa;

static int in_hzero(uint64_t pa)
{
    return hzero_pa && pa >= hzero_pa && pa < hzero_pa + HUGE_SIZE;
}

/* 0: mapped; 1: not (the 4 KiB zero page as usual) */
static int huge_zero_fault(struct proc *p, struct vma *v, uint64_t va)
{
    uint64_t base = va & ~(HUGE_SIZE - 1);
    if (!thp_ok(p, v, base) || vm_next(p->mm->pml4, base, base + HUGE_SIZE) != base + HUGE_SIZE)
        return 1;
    if (!hzero_pa && !(hzero_pa = frame_alloc_huge()))
        return 1;
    for (uint64_t k = 0; k < HUGE_SIZE; k += PAGE_SIZE)
        frame_ref(hzero_pa + k);
    if (vm_map_huge(p->mm->pml4, base, hzero_pa, PTE_U | nx(v)) < 0) {
        for (uint64_t k = 0; k < HUGE_SIZE; k += PAGE_SIZE)
            frame_free(hzero_pa + k);
        return 1;
    }
    return 0;
}

/* a read fault: the zero page over the 2 MiB's other unmapped pages too
   (one fault for them all, as Linux's huge zero page) where thp_ok */
static void zero_around(struct proc *p, struct vma *v, uint64_t va, uint64_t z)
{
    uint64_t base = va & ~(HUGE_SIZE - 1);
    if (!thp_ok(p, v, base))
        return;
    uint64_t f = PTE_U | nx(v);
    for (uint64_t a = base; a < base + HUGE_SIZE; a += PAGE_SIZE) {
        if (a == va || vm_entry(p->mm->pml4, a) || (swap_used && vm_get_soft(p->mm->pml4, a)))
            continue;                   /* (a page, or one put out to swap) */
        if (vm_map(p->mm->pml4, a, z, f) < 0)
            return;
        frame_ref(z);
    }
}

/* force: a debugger's read of a PROT_NONE region. 0; -1: the access is
   not allowed (SIGSEGV); -ENOMEM: no memory for the page (ticket 0110:
   the caller makes room, mm/oom.c, and tries again) */
static int fault(struct proc *p, uint64_t va, int write, int force)
{
    int tries = 0;
again:;
    struct vma *v = uvm_find(p, va);
    if (!v && uvm_grow_down(p, va))
        v = uvm_find(p, va);
    if (!v || (v->prot == 0 && !force) || (write && !(v->prot & PROT_WRITE)))
        return -1;
    va = PAGE_ROUND_DOWN(va);
    if (v->flags & VMA_IO) {            /* device memory: its own page, uncached or write-combining */
        if (!v->prot)
            return -1;                  /* (not even a debugger's: uvm_access leaves it) */
        if (vm_entry(p->mm->pml4, va) & PTE_P)
            return 0;
        uint64_t f = PTE_U | PTE_NX | pte_device(v->flags & VMA_WC) | ((v->prot & PROT_WRITE) ? PTE_W : 0);
        uint64_t pa = v->off + (va - v->start);
        /* a reference, as for any page: the unmap frees one. Device memory
           has no count (frame_ref, frame_free: nothing); RAM behind such a
           region (a framebuffer in RAM) must not lose one it never gave
           (ticket 0034) */
        frame_ref(pa);
        if (vm_map(p->mm->pml4, va, pa, f) < 0) {
            frame_free(pa);
            return -ENOMEM;
        }
        return 0;
    }
    uint64_t e = vm_entry(p->mm->pml4, va);
    if (e & PTE_P) {
        if (!write || (e & PTE_W)) {
            vm_used(p->mm->pml4, va);
            return 0;                   /* already fine (another thread got here first, or vm_young's asking) */
        }
        if (v->shared) {                /* shared memory is written in place */
            if (v->ip)                  /* (a file's: written back by bdflush) */
                fs_page_dirtied(v->ip, (va - v->start + v->off) / PAGE_SIZE);
            vm_protect(p->mm->pml4, va, PTE_U | PTE_W | nx(v));
            return 0;
        }
        /* copy on write: a page fork left shared, in a writable region */
        uint64_t old = PTE_ADDR(e);
        if (!shared_frame(old)) {
            vm_protect(p->mm->pml4, va, PTE_U | PTE_W | nx(v));     /* the last sharer (or a device's) keeps it */
            return 0;
        }
        if (old == zero_pa && huge_from_zero(p, v, va) == 0)
            return 0;
        if (in_hzero(old)) {            /* the huge zero page written: a huge page of its own */
            uint64_t base = va & ~(HUGE_SIZE - 1);
            if (vm_unmap_huge(p->mm->pml4, base)) {
                frames_free_huge(hzero_pa);     /* (its references; the kernel's stay) */
                huge_or_page(p, v, va);
                return 0;
            }
            /* (split already: this page copied as any shared one) */
        }
        uint64_t npa = user_frame(p, va);
        if (!npa)
            return -ENOMEM;
        if (old != zero_pa)
            memcpy(P2V(npa), P2V(old), PAGE_SIZE);      /* (frame_alloc's are zeroed) */
        vm_unmap(p->mm->pml4, va);
        frame_free(old);
        if (vm_map(p->mm->pml4, va, npa, PTE_U | PTE_W | nx(v)) < 0) {
            frame_free(npa);
            return -ENOMEM;
        }
        return 0;
    }
    /* a PROT_NONE region's page, brought in for a debugger (force): there,
       but not for user mode, as mprotect would have it */
    uint64_t flags = uvm_page_flags(v), user = flags & ~PTE_W;
    if (swap_used) {                    /* a page put out to swap (mm/swap.c): back in, a copy of its own */
        uint64_t sv = vm_get_soft(p->mm->pml4, va);
        if (sv) {
            int r = swap_in(p, va, sv);
            return r == -ENOMEM ? -ENOMEM : r < 0 ? -EFAULT : 0;     /* (unreadable: SIGBUS) */
        }
    }
    if (v->ip) {
        /* a file's page, from the page cache: a shared mapping uses it
           itself; a private one reads it, and copies it on a write */
        uint64_t index = (va - v->start + v->off) / PAGE_SIZE, fpa = 0;
        /* a regular file's page wholly past its end: SIGBUS, as Linux
           (-EFAULT here: the trap's BUS_ADRERR). A file cut short under a
           mapping (uvm_file_shrunk) faults so; systemd's journal reader
           counts on it (test-journal-interleaving). The ELF loader maps a
           file only up to its segments' last file page, inside the file. */
        if (index * PAGE_SIZE >= v->ip->size && (v->ip->mode & S_IFMT) == S_IFREG)
            return -EFAULT;
        if (index * PAGE_SIZE < v->ip->size) {
            /* fs_page may sleep on the disk: the region may change under
               it, its file be let go. Held, and looked at again after. */
            struct vma was = *v;
            struct inode *ip = v->ip;
            inode_hold(ip);
            int r = fs_page(ip, index, &fpa, v->shared && (v->prot & PROT_WRITE));
            /* a hole under a shared mapping, read first (a read-only
               mapping, or a read before the write): the page is made in
               the file all the same, as Linux's shmem does. A private
               zero page would never see the file's later writes (another
               process's through its own mapping: NOT's window buffers,
               ticket 0084). (Files with their own ops: their getpage) */
            if (r == 0 && !fpa && v->shared)
                r = fs_page(ip, index, &fpa, 1);
            if (!p->mm) {               /* (another process's, gone meanwhile: ptrace, /proc/pid/mem) */
                inode_drop(ip);
                return -1;
            }
            /* (nor a page there now, or one written and put out to swap meanwhile) */
            int same = same_region(p, va, v, &was) && !(vm_entry(p->mm->pml4, va) & PTE_P) &&
                       !(swap_used && vm_get_soft(p->mm->pml4, va));
            inode_drop(ip);
            if (!same) {
                if (++tries < 16)
                    goto again;         /* (the fault as it now stands; the page is cached) */
                return -1;
            }
            if (r < 0)
                return r == -ENOMEM ? -ENOMEM : -1;
        }
        /* (a private page of another colour than its address: a copy, as if written) */
        if (fpa && (v->shared || (!write && same_colour(va, fpa)))) {
            /* a shared mapping's page writable only once written (the
               write faults again here first): so bdflush knows it */
            uint64_t fl = v->shared && write ? flags : user;
            if (v->shared && write)
                fs_page_dirtied(v->ip, index);
            if (vm_map(p->mm->pml4, va, fpa, fl) < 0)
                return -ENOMEM;
            frame_ref(fpa);
            return 0;
        }
        if (fpa) {
            uint64_t npa = user_frame(p, va);
            if (!npa)
                return -ENOMEM;
            memcpy(P2V(npa), P2V(fpa), PAGE_SIZE);
            if (vm_map(p->mm->pml4, va, npa, flags) < 0) {
                frame_free(npa);
                return -ENOMEM;
            }
            return 0;
        }
        /* past the end of the file, or a hole: zeros */
    } else if (!write && !force && !v->shared && (v->prot & PROT_READ)) {
        if (huge_zero_fault(p, v, va) == 0)
            return 0;
        uint64_t z = zero_page();       /* read first: the zero page, read-only */
        if (z) {
            if (vm_map(p->mm->pml4, va, z, user) < 0)
                return -ENOMEM;
            frame_ref(z);
            zero_around(p, v, va, z);
            return 0;
        }
    }
    if (!v->ip && !force && huge_fault(p, v, va) == 0)
        return 0;
    uint64_t pa = user_frame(p, va);
    if (!pa)
        return -ENOMEM;
    if (vm_map(p->mm->pml4, va, pa, flags) < 0) {
        frame_free(pa);
        return -ENOMEM;
    }
    return 0;
}

/* uvm_access found no memory for a page of t's: room made as the trap makes
   it (the page cache, then swap, then somebody killed), and 1: again. Another
   process's page only a few times: its cgroup's limit is not ours to wait for */
static int make_room(struct proc *t, int *tries)
{
    if (!current || oom_victim(current->tgid) || (t != current && ++*tries > 16) || !oom_kill() || oom_victim(current->tgid))
        return 0;
    yield();
    return 1;
}

/* Another process's memory (ptrace, process_vm_readv; exec's new image): n bytes at va, to or
   from the kernel buffer buf. Pages come in as its own faults would bring
   them. force (ptrace's POKETEXT) writes a private page the region does
   not allow writing, as a copy of its own, read-only still. m: t's memory
   as the caller found it (mm_hold): a fault may sleep, and t exit or exec
   meanwhile; then it stops. Returns the bytes done, or -1 if none could be. */
long uvm_access(struct proc *t, struct mm *m, uint64_t va, void *buf, uint64_t n, int write, int force)
{
    uint64_t done = 0;
    int tries = 0;
    while (done < n && m && t->mm == m) {
        uint64_t a = va + done, page = PAGE_ROUND_DOWN(a);
        uint64_t chunk = PAGE_SIZE - (a - page);
        if (chunk > n - done)
            chunk = n - done;
        struct vma *v = uvm_find(t, a);
        if (!v || a >= USER_TOP || (v->flags & VMA_IO))
            break;                      /* (device memory: not through P2V, not by anyone) */
        int may_write = (v->prot & PROT_WRITE) != 0;
        if (!force && (v->prot == 0 || (write && !may_write) || (!write && !(v->prot & PROT_READ))))
            break;
        if (write && !may_write && v->shared)
            break;                      /* not even a debugger writes a shared file's text */
        uint64_t e = vm_entry(t->mm->pml4, page);
        if (!(e & PTE_P) || (write && may_write && !(e & PTE_W))) {
            /* (it may sleep: then the region, even t, may have changed;
               all looked at again) */
            int r = fault(t, a, write && may_write, 1);
            if (r == -ENOMEM ? !make_room(t, &tries) : r < 0 || ++tries > 16)
                break;
            continue;
        }
        uint64_t pa = PTE_ADDR(e);
        if (write && !may_write && (shared_frame(pa) || v->ip)) {
            uint64_t npa = user_frame(t, page);   /* the debugger's own copy of the page */
            if (!npa) {
                if (make_room(t, &tries))
                    continue;           /* (all looked at again) */
                break;
            }
            memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
            vm_unmap(t->mm->pml4, page);
            frame_free(pa);
            if (vm_map(t->mm->pml4, page, npa, e & (PTE_U | PTE_W | PTE_P | PTE_NX)) < 0) {
                frame_free(npa);
                break;
            }
            pa = npa;
        }
        if (write)
            memcpy((char *)P2V(pa) + (a - page), (const char *)buf + done, chunk);
        if (write && !(e & PTE_NX))
            vm_code_written(pa + (a - page), chunk);    /* (a debugger's breakpoint) */
        if (!write)
            memcpy((char *)buf + done, (const char *)P2V(pa) + (a - page), chunk);
        done += chunk;
    }
    return done ? (long)done : -1;
}

static uint64_t pte_flags(int prot)
{
    if (prot == 0)
        return PTE_NX;                  /* present, but not for user mode */
    return PTE_U | ((prot & PROT_WRITE) ? PTE_W : 0) | ((prot & PROT_EXEC) ? 0 : PTE_NX);
}

/* mprotect's pages: [lo, hi) is whole regions, already given prot */
static int protect_pages(struct proc *p, uint64_t lo, uint64_t hi, int prot);

int uvm_protect_pages(struct proc *p, uint64_t lo, uint64_t hi, int prot)
{
    tlb_defer_begin();                  /* (one shootdown for the call) */
    int r = protect_pages(p, lo, hi, prot);
    tlb_defer_end();
    return r;
}

static int protect_pages(struct proc *p, uint64_t lo, uint64_t hi, int prot)
{
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi; va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi)) {
        uint64_t pa = vm_lookup(p->mm->pml4, va);
        struct vma *v = uvm_find(p, va);
        if (pa && (prot & PROT_WRITE) && shared_frame(pa) && !v->shared) {
            /* shared (a file's page, or the other side of a fork): copy it first */
            uint64_t npa = user_frame(p, va);
            if (!npa)
                return -2;
            vm_unmap(p->mm->pml4, va);
            tlb_defer_now();            /* (no write through an old translation after the copy) */
            memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
            frame_free(pa);
            if (vm_map(p->mm->pml4, va, npa, pte_flags(prot)) < 0) {
                frame_free(npa);
                return -2;
            }
            continue;
        }
        uint64_t fl = pte_flags(prot);
        if (v && v->ip && v->shared)
            fl &= ~PTE_W;               /* (writable at its next write: a fault, so bdflush knows) */
        if (v && (v->flags & VMA_IO))   /* device memory stays uncached or write-combining, and never
                                           code (it became cacheable: the second audit) */
            fl = (fl & ~(uint64_t)(PTE_PCD | PTE_PWT)) | pte_device(v->flags & VMA_WC) | PTE_NX;
        vm_protect(p->mm->pml4, va, fl);
    }
    return 0;
}

/* fork: the same regions and the same pages. Read-only pages are simply
   shared; writable ones too, but write-protected on both sides, so the
   first write to one copies it (uvm_fault); MAP_SHARED ones stay shared,
   and a private page pinned for a device is copied for the child now.
   madvise's marks: a DONTFORK region is left out (the heap, which must be
   there, comes empty), a WIPEONFORK one comes empty. */
static int copy_regions(struct proc *dst, struct proc *src);

int uvm_copy(struct proc *dst, struct proc *src)
{
    int r = copy_regions(dst, src);
    uvm_index(dst->mm);                 /* (what was copied, failed or not: the tree as the list) */
    return r;
}

static int copy_regions(struct proc *dst, struct proc *src)
{
    struct vma **tail = &dst->mm->vmas;
    for (struct vma *v = src->mm->vmas; v; v = v->next) {
        if ((v->flags & VMA_DONTFORK) && v != src->mm->heap)
            continue;
        struct vma *n = vma_clone(v);
        if (!n)
            return -1;
        n->flags &= ~VMA_LOCKED;        /* (a child inherits no memory locks, as Linux) */
        n->next = 0;
        *tail = n;
        tail = &n->next;
        if (v == src->mm->heap)
            dst->mm->heap = n;
        /* shared memory stays writable on both sides; device memory is
           faulted in again by the child */
        if (v->flags & (VMA_DONTFORK | VMA_WIPEONFORK | VMA_IO))
            continue;
        /* (a file's shared page read-only in the child: its first write
           there faults, and bdflush hears of it) */
        uint64_t flags = v->shared && !v->ip ? pte_flags(v->prot) : pte_flags(v->prot) & ~PTE_W;
        for (uint64_t va = vm_next(src->mm->pml4, v->start, v->end); va < v->end;
             va = vm_next(src->mm->pml4, va + PAGE_SIZE, v->end)) {
            uint64_t pa = vm_lookup(src->mm->pml4, va);
            if (!pa)
                continue;
            if (!v->shared && frame_pins(pa)) {
                /* a device's page (DMA): the parent keeps it, writable
                   still, and the child has a copy (Linux: the same) */
                uint64_t npa = user_frame(dst, va);
                if (!npa)
                    return -1;
                memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
                if (vm_map(dst->mm->pml4, va, npa, pte_flags(v->prot)) < 0) {
                    frame_free(npa);
                    return -1;
                }
                continue;
            }
            if ((v->prot & PROT_WRITE) && !v->shared)
                vm_protect(src->mm->pml4, va, flags);
            if (vm_map(dst->mm->pml4, va, pa, flags) < 0)
                return -1;
            frame_ref(pa);
        }
        /* pages put out to swap: the child names the same entries */
        for (uint64_t va = swap_used ? vm_next_soft(src->mm->pml4, v->start, v->end) : v->end; va < v->end;
             va = vm_next_soft(src->mm->pml4, va + PAGE_SIZE, v->end)) {
            uint64_t sv = vm_get_soft(src->mm->pml4, va);
            if (!sv)
                continue;
            if (vm_set_soft(dst->mm->pml4, va, sv) < 0)
                return -1;
            swap_ref(sv);
        }
    }
    return 0;
}

/* ---- pages and address spaces (the page tables stay in here) -------- */

void uvm_init(void)
{
    vm_init();
    /* does the arch keep a swap entry? (asked on a space of its own) */
    uint64_t t = vm_create();
    if (t) {
        vm_soft_ok = vm_set_soft(t, 0x400000, 1) == 0 && vm_get_soft(t, 0x400000) == 1;
        vm_set_soft(t, 0x400000, 0);
        vm_destroy(t);
    }
}

int uvm_space_new(struct mm *m)
{
    m->pml4 = vm_create();
    return m->pml4 ? 0 : -ENOMEM;
}

void uvm_space_free(struct mm *m)
{
    swap_drop_range(m->pml4, 0, USER_TOP);     /* (its entries in swap let go) */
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

/* the first mapped page in [va, end), or end */
uint64_t uvm_next(struct proc *p, uint64_t va, uint64_t end)
{
    return vm_next(p->mm->pml4, va, end);
}

uint64_t uvm_resident(struct proc *p, uint64_t lo, uint64_t hi)
{
    uint64_t n = 0;
    for (uint64_t va = vm_next(p->mm->pml4, lo, hi); va < hi;
         va = vm_next(p->mm->pml4, va + PAGE_SIZE, hi))
        n++;
    return n;
}

/* are the pages a mapping of m shows ip's? (an overlay's file mapped, its
   upper file marked and listed: fs_page_dirtied) */
static int shows(struct inode *m, const struct inode *ip)
{
    while (m && m != ip)
        m = fs_backing(m);
    return m != 0;
}

/* bdflush's, every 30 s: the pages shared mappings wrote, written to
   their files (write-protected again first, in every mapping: a write
   meanwhile faults and marks the page anew, for the next time). Before,
   only msync, fsync, munmap and sync wrote them. */
static void reprotect(struct inode *ip, uint64_t index)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || !p->mm)
            continue;
        for (struct vma *v = p->mm->vmas; v; v = v->next) {
            if (!v->shared || !shows(v->ip, ip) || v->off / PAGE_SIZE > index ||
                index - v->off / PAGE_SIZE >= (v->end - v->start) / PAGE_SIZE)
                continue;
            uint64_t va = v->start + index * PAGE_SIZE - v->off;
            if (vm_entry(p->mm->pml4, va) & PTE_P)
                vm_protect(p->mm->pml4, va, uvm_page_flags(v) & ~PTE_W);
        }
    }
}

/* ip taken off the list (held): its marked pages written. Each frame held
   meanwhile (ext2_reclaim drops only a page nobody else holds), the marks
   cleared and the pages write-protected first: a write meanwhile faults
   and marks it anew, for the next time */
static void flush_one(struct inode *ip)
{
    uint64_t n = ip->mdirty_all ? (ip->npages + 7) / 8 : ip->mdirty_n;
    uint8_t *bits = n ? kmalloc(n) : 0;
    uint64_t *held = n ? kmalloc(n * 8 * sizeof *held) : 0;
    if (n && (!bits || !held)) {
        kfree(bits);
        kfree(held);
        fs_writeback(ip);               /* (no memory for the list: all of it, the old way) */
        if (ip->mdirty)
            memset(ip->mdirty, 0, ip->mdirty_n);
        ip->mdirty_any = ip->mdirty_all = 0;
        inode_drop(ip);
        return;
    }
    if (ip->mdirty_all)
        memset(bits, 0xff, n);
    else if (n)
        memcpy(bits, ip->mdirty, n);
    for (uint64_t k = 0; k < n * 8; k++) {
        held[k] = 0;
        if ((bits[k / 8] & (1 << (k % 8))) && k < ip->npages && ip->pages[k]) {
            held[k] = ip->pages[k];
            frame_ref(held[k]);
        }
    }
    if (ip->mdirty)
        memset(ip->mdirty, 0, ip->mdirty_n);
    ip->mdirty_any = ip->mdirty_all = 0;
    tlb_defer_begin();
    for (uint64_t k = 0; k < n * 8; k++)
        if (held[k])
            reprotect(ip, k);
    tlb_defer_end();                    /* (no write through an old translation from here on) */
    for (uint64_t k = 0; k < n * 8; k++)
        if (held[k]) {
            fs_writepage(ip, k);        /* (may sleep) */
            frame_free(held[k]);
        }
    kfree(bits);
    kfree(held);
    inode_drop(ip);
}

void uvm_flush_mapped(void)
{
    /* (those there now: a file written again meanwhile is back on the list, for the next time) */
    for (int n = fs_mdirty_files(); n-- > 0;) {
        struct inode *ip = fs_mdirty_take();
        if (!ip)
            break;
        flush_one(ip);
    }
}

/* A file cut short: every mapping's pages of it from the new end on go,
   private copies too (Linux's truncate: unmap_mapping_range with
   even_cows), so the next touch faults, and past the end that is SIGBUS.
   Threads sharing a space walk it again: dropping twice changes nothing. */
void uvm_file_shrunk(struct inode *ip, uint64_t size)
{
    uint64_t from = PAGE_ROUND_UP(size);
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED || !p->mm)
            continue;
        for (struct vma *v = p->mm->vmas; v; v = v->next) {
            if (!shows(v->ip, ip) || v->off + (v->end - v->start) <= from)
                continue;               /* (an overlay's mapping of it too: a cut made under it) */
            uvm_discard(p, from > v->off ? v->start + (from - v->off) : v->start, v->end);
        }
    }
}

void uvm_discard(struct proc *p, uint64_t lo, uint64_t hi)
{
    if (lo > hi || hi > USER_TOP)
        return;                         /* (ticket 0019: as vma.c's range_sane) */
    tlb_defer_begin();                  /* (one shootdown for the range) */
    uint64_t pml4 = p->mm->pml4;
    for (uint64_t va = vm_next(pml4, lo, hi); va < hi;) {
        uint64_t base;
        if (!(va & (HUGE_SIZE - 1)) && va + HUGE_SIZE <= hi && (base = vm_unmap_huge(pml4, va))) {
            /* a whole huge page: its entry gone, its 512 frames freed after
               the range's shootdown (not split first: ticket 0107) */
            frames_free_huge_flushed(base);
            va = vm_next(pml4, va + HUGE_SIZE, hi);
            continue;
        }
        frame_free_flushed(vm_unmap(pml4, va));
        va = vm_next(pml4, va + PAGE_SIZE, hi);
    }
    tlb_defer_end();
    swap_drop_range(pml4, lo, hi);
}

int uvm_install(struct proc *p, uint64_t va, uint64_t pa, int write)
{
    swap_drop_range(p->mm->pml4, va, va + PAGE_SIZE);
    uint64_t old = vm_unmap(p->mm->pml4, va);
    if (old)
        frame_free(old);
    struct vma *v = uvm_find(p, va);
    /* as the region allows: a PROT_NONE one's page out of user reach (a
       MAP_HUGETLB PROT_NONE mmap was reachable; ticket 0055), writable
       only where it may be written */
    uint64_t fl = !v ? PTE_NX : (v->prot ? PTE_U : 0) | nx(v) | (write && (v->prot & PROT_WRITE) ? PTE_W : 0);
    return vm_map(p->mm->pml4, va, pa, fl) < 0 ? -ENOMEM : 0;
}

static int move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len);

int uvm_move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len)
{
    tlb_defer_begin();                  /* (one shootdown for the move) */
    int r = move_pages(p, from, to, len);
    tlb_defer_end();
    return r;
}

static int move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len)
{
    for (uint64_t off = vm_next(p->mm->pml4, from, from + len) - from; off < len;
         off = vm_next(p->mm->pml4, from + off + PAGE_SIZE, from + len) - from) {
        uint64_t e = vm_entry(p->mm->pml4, from + off);
        if (!(e & PTE_P))
            continue;
        uint64_t pa = vm_unmap(p->mm->pml4, from + off);
        if (!same_colour(pa, to + off) && pa != frame_kept && !(e & (PTE_PCD | PTE_PWT))) {
            uint64_t npa = user_frame(p, to + off);     /* (private: sys_mremap moves no shared page so) */
            if (npa) {
                tlb_defer_now();        /* (no write through an old translation after the copy) */
                memcpy(P2V(npa), P2V(pa), PAGE_SIZE);
            }
            frame_free_flushed(pa);
            if (!npa)
                return -ENOMEM;
            pa = npa;
        }
        if (vm_map(p->mm->pml4, to + off, pa, e & (PTE_U | PTE_W | PTE_NX | PTE_PCD | PTE_PWT)) < 0) {
            /* (with its cache type: a device's page moved stays uncached) */
            frame_free_flushed(pa);
            return -ENOMEM;
        }
    }
    /* pages put out to swap go with the region */
    for (uint64_t off = swap_used ? vm_next_soft(p->mm->pml4, from, from + len) - from : len; off < len;
         off = vm_next_soft(p->mm->pml4, from + off + PAGE_SIZE, from + len) - from) {
        uint64_t sv = vm_get_soft(p->mm->pml4, from + off);
        if (!sv)
            continue;
        if (vm_set_soft(p->mm->pml4, to + off, sv) < 0)
            return -ENOMEM;             /* (it stays where it was: let go with the old range) */
        vm_set_soft(p->mm->pml4, from + off, 0);
    }
    return 0;
}

/* a shared region on device memory [pa, pa + len) (a framebuffer), its
   pages faulted in as they are touched; never freed, never copied. hold:
   the gated device's file the memory is, held by the region (and its
   copies) so the device is not released, and given to another driver,
   while it is mapped; 0 for memory that is no driver's (the boot
   framebuffer) */
long uvm_map_device(struct proc *p, uint64_t len, int prot, uint64_t pa, int wc, struct file *hold)
{
    len = PAGE_ROUND_UP(len);
    if (!uvm_may_grow(p, len, 0))
        return -ENOMEM;                 /* (RLIMIT_AS; a device's memory is shared: not data) */
    uint64_t va = uvm_unmapped(p, len, 0);
    if (!va)
        return -ENOMEM;
    struct vma *v = uvm_new(p, va, va + len, prot);
    if (!v)
        return -ENOMEM;
    v->shared = 1;
    v->flags |= VMA_IO | VMA_DONTDUMP | (wc ? VMA_WC : 0);
    v->off = pa;
    v->file = hold ? file_dup(hold) : 0;
    return (long)va;
}

/* ---- placing mappings: any free stretch of the address space ---------- */

long uvm_place(struct proc *p, uint64_t addr, uint64_t len, int fixed)
{
    if (!fixed) {
        uint64_t va = uvm_unmapped(p, len, addr);
        return va ? (long)va : -ENOMEM;
    }
    if ((addr & (PAGE_SIZE - 1)) || addr >= USER_TOP || len > USER_TOP - addr)
        return -EINVAL;
    if (!uvm_low_ok(addr))
        return -EPERM;                  /* (below vm.mmap_min_addr) */
    if (fixed == 2) {                   /* MAP_FIXED_NOREPLACE: by regions, not page by page */
        if (uvm_overlap(p, addr, addr + len))
            return -EEXIST;
    } else {
        if (uvm_sealed(p, addr, addr + len))
            return -EPERM;
        uvm_remove(p, addr, addr + len);
    }
    return (long)addr;
}

/* anywhere (addr a hint), at an address of the colour of like: a file's
   mapping, of its offset (mm.h) */
long uvm_place_like(struct proc *p, uint64_t addr, uint64_t len, uint64_t like)
{
    uint64_t va = uvm_unmapped(p, len, addr), more = (uint64_t)colour_mask * PAGE_SIZE;
    if (va && !same_colour(va, like)) {
        va = uvm_unmapped(p, len + more, 0);
        va += va ? (like - va) & more : 0;
    }
    return va ? (long)va : -ENOMEM;
}

int uvm_populate(struct proc *p, struct vma *v)
{
    (void)p; (void)v;
    return 0;                           /* the file's pages come in on first touch */
}

int uvm_grow(struct proc *p, uint64_t from, uint64_t to)
{
    /* the region ending at from grows to to (brk, mremap in place): within
       RLIMIT_AS, and RLIMIT_DATA if it is private writable (ticket 0066) */
    struct vma *v = from ? uvm_find(p, from - 1) : 0;
    int data = !v || (!v->shared && (v->prot & PROT_WRITE));
    if (p->mm->heap && p->mm->heap->end == from)
        data = 1;                       /* (the heap, empty at first: no region at from - 1) */
    return to <= from || uvm_may_grow(p, to - from, data) ? 0 : -1;
}
