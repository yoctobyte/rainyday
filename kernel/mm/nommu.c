/* Gibux: a process's memory without an MMU (ticket 0005). Every address is
 * a bus address, the same for the kernel and every process; nothing is
 * protected and nothing faults. A region (mm/vma.c) is memory that is
 * there: the kernel reaches a process's memory directly, so the uvm calls
 * that move pages between page tables have little to do here.
 *
 * What a no-MMU system cannot do, it refuses: fork's copy (two processes
 * would want the same addresses: vfork and clone with CLONE_VM work),
 * device mappings. Programs are loaded by the arch's loader (from flash,
 * ticket 0014), not by the ELF loader of mm/uvm.c's world.
 */
#include "../proc.h"
#include "../mm.h"
#include "../errno.h"
#include "../lib/string.h"

uint64_t page_tables;                   /* (none: /proc/meminfo's PageTables is 0) */
int randomize_va_space;                 /* (no address-space layout to randomise) */

int uvm_fault(struct proc *p, uint64_t va, int write)
{
    (void)p; (void)va; (void)write;
    return -1;                          /* nothing is filled in on demand */
}

/* a debugger's or /proc/<pid>/mem's access to t's memory: within its regions */
long uvm_access(struct proc *t, uint64_t va, void *buf, uint64_t n, int write, int force)
{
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

void uvm_init(void)
{
}

int uvm_space_new(struct mm *m)
{
    (void)m;
    return 0;
}

void uvm_space_free(struct mm *m)
{
    (void)m;
}

void uvm_switch(struct mm *m)
{
    (void)m;
}

void uvm_leave(void)
{
}

/* the memory at va (the "frame" is the page itself) */
uint64_t uvm_lookup(struct proc *p, uint64_t va)
{
    return uvm_find(p, va) ? PAGE_ROUND_DOWN(va) : 0;
}

uint64_t uvm_resident(struct proc *p, uint64_t lo, uint64_t hi)
{
    (void)p;
    return (hi - lo) / PAGE_SIZE;       /* all of it, always */
}

void uvm_discard(struct proc *p, uint64_t lo, uint64_t hi)
{
    (void)p; (void)lo; (void)hi;        /* MADV_DONTNEED keeps the memory, as on Linux without an MMU */
}

int uvm_install(struct proc *p, uint64_t va, uint64_t pa, int write)
{
    (void)p; (void)va; (void)pa; (void)write;
    return -ENOMEM;                     /* no page to put anywhere else */
}

int uvm_move_pages(struct proc *p, uint64_t from, uint64_t to, uint64_t len)
{
    (void)p; (void)from; (void)to; (void)len;
    return -ENOMEM;                     /* mremap cannot move memory others may point into */
}

long uvm_map_device(struct proc *p, uint64_t len, int prot, uint64_t pa)
{
    (void)p; (void)len; (void)prot; (void)pa;
    return -ENODEV;
}

/* ---- the kernel's own large blocks: contiguous frames ---------------- */

void *kpages_alloc(uint64_t pages)
{
    uint64_t pa = frames_alloc_contig(pages, PAGE_SIZE);
    return pa ? P2V(pa) : 0;
}

void kpages_free(void *p, uint64_t pages)
{
    for (uint64_t i = 0; i < pages; i++)
        frame_free(V2P(p) + i * PAGE_SIZE);
}

uint64_t kpages_span(void)
{
    return 0;                           /* no address range of their own */
}

/* ---- programs: the arch's loader (ticket 0014) ---------------------- */

int elf_exec(struct proc *p, struct inode *ip, const char *execfn, char *const argv[],
             char *const envp[], uint64_t *entry, uint64_t *user_rsp)
{
    (void)p; (void)ip; (void)execfn; (void)argv; (void)envp; (void)entry; (void)user_rsp;
    return -ENOEXEC;
}

void elf_auxv_creds(struct proc *p, int secure)
{
    (void)p; (void)secure;
}
