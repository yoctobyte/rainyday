/* Gibux: load a static ELF64 executable and build its initial stack, the
   way Linux's binfmt_elf does for a program without PT_INTERP. */
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"
#include "kmalloc.h"

#define EI_NIDENT 16
#define ET_EXEC   2
#define EM_X86_64 62
#define PT_LOAD   1
#define PT_INTERP 3
#define PF_X 1
#define PF_W 2
#define PF_R 4
#define MAX_PHDRS 16

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;

/* auxiliary vector keys */
#define AT_NULL   0
#define AT_PHDR   3
#define AT_PHENT  4
#define AT_PHNUM  5
#define AT_PAGESZ 6
#define AT_ENTRY  9
#define AT_UID    11
#define AT_EUID   12
#define AT_GID    13
#define AT_EGID   14
#define AT_RANDOM 25
#define AT_EXECFN 31

/* Copy n bytes to user address va of p, faulting pages in as needed. */
static int copy_out(struct proc *p, uint64_t va, const void *src, size_t n)
{
    const char *s = src;
    while (n) {
        uint64_t pa = vm_lookup(p->mm->pml4, va);
        if (!pa) {
            if (uvm_fault(p, va, 1) < 0 && uvm_fault(p, va, 0) < 0)
                return -EFAULT;
            pa = vm_lookup(p->mm->pml4, va);
        }
        size_t off = va & (PAGE_SIZE - 1);
        size_t chunk = PAGE_SIZE - off;
        if (chunk > n)
            chunk = n;
        memcpy((char *)P2V(pa) + off, s, chunk);
        va += chunk;
        s += chunk;
        n -= chunk;
    }
    return 0;
}

/* Copy file bytes [off, off+n) to user address va of p. */
static int load_bytes(struct proc *p, struct inode *ip, uint64_t off, uint64_t va, uint64_t n)
{
    char buf[512];
    while (n) {
        uint64_t chunk = n < sizeof buf ? n : sizeof buf;
        if (fs_read(ip, off, buf, chunk) != (long)chunk || copy_out(p, va, buf, chunk) < 0)
            return -EIO;
        off += chunk;
        va += chunk;
        n -= chunk;
    }
    return 0;
}

/* A segment's file bytes into place. A read-only segment of a file in
   RAM maps the file's own frames (shared, counted); anything else is
   copied into fresh pages. */
static int load_segment(struct proc *p, struct inode *ip, const Elf64_Phdr *ph, uint64_t va)
{
    uint64_t lo = PAGE_ROUND_DOWN(va);
    uint64_t file_lo = ph->p_offset - (va - lo);
    int share = !(ph->p_flags & PF_W) && !ip->gen && (ip->ops ? ip->ops->getpage != 0 : ip->pages != 0) &&
                (ph->p_offset & (PAGE_SIZE - 1)) == (va & (PAGE_SIZE - 1));
    if (share) {
        uint64_t end = va + ph->p_filesz;           /* file bytes end here */
        uint64_t full_end = va + ph->p_memsz;
        uint64_t flags = PTE_U;                      /* read (and run) only */
        for (uint64_t pva = lo; pva < end; pva += PAGE_SIZE) {
            uint64_t fpage = (file_lo + (pva - lo)) / PAGE_SIZE;
            int last = pva + PAGE_SIZE >= end;
            /* a last page that must end in zeros (bss) is copied */
            if (last && full_end > end) {
                uint64_t from = pva > va ? pva : va;
                if (load_bytes(p, ip, ph->p_offset + (from - va), from, end - from) < 0)
                    return -EIO;
                break;
            }
            uint64_t pa;
            if (fs_page(ip, fpage, &pa, 0) < 0)
                return -EIO;
            if (pa) {
                if (vm_map(p->mm->pml4, pva, pa, flags) < 0)
                    return -ENOMEM;
                frame_ref(pa);
            }                           /* else a hole: zeros on first touch */
        }
        return 0;
    }
    if (load_bytes(p, ip, ph->p_offset, va, ph->p_filesz) < 0)
        return -EIO;
    return 0;
}

#define ET_DYN      3
#define PT_PHDR     6
#define PIE_BASE    0x0000555555554000UL   /* where a position-independent program goes */
#define INTERP_BASE 0x00007F0000000000UL   /* and its interpreter (the dynamic linker) */
#define AT_BASE     7

struct loaded {
    uint64_t entry, phdr, phnum, bias, end;
    char interp[128];
};

/* Map the PT_LOAD segments of ip into p at bias (ET_DYN) or as linked. */
static int load_image(struct proc *p, struct inode *ip, uint64_t dyn_base, struct loaded *out)
{
    Elf64_Ehdr eh;
    Elf64_Phdr ph[MAX_PHDRS];
    if (fs_read(ip, 0, &eh, sizeof eh) != (long)sizeof eh ||
        memcmp(eh.e_ident, "\177ELF", 4) != 0 || eh.e_ident[4] != 2 ||
        eh.e_machine != EM_X86_64)
        return -ENOEXEC;
    if ((eh.e_type != ET_EXEC && eh.e_type != ET_DYN) || eh.e_phnum > MAX_PHDRS ||
        eh.e_phentsize != sizeof(Elf64_Phdr))
        return -ENOEXEC;
    long phbytes = (long)(eh.e_phnum * sizeof(Elf64_Phdr));
    if (fs_read(ip, eh.e_phoff, ph, (uint64_t)phbytes) != phbytes)
        return -ENOEXEC;

    uint64_t bias = eh.e_type == ET_DYN ? dyn_base : 0;
    out->interp[0] = 0;
    out->phdr = 0;
    out->end = 0;
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            if (ph[i].p_filesz == 0 || ph[i].p_filesz >= sizeof out->interp ||
                fs_read(ip, ph[i].p_offset, out->interp, ph[i].p_filesz) != (long)ph[i].p_filesz)
                return -ENOEXEC;
            out->interp[ph[i].p_filesz] = 0;
        } else if (ph[i].p_type == PT_PHDR) {
            out->phdr = ph[i].p_vaddr + bias;
        }
    }
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        uint64_t va = ph[i].p_vaddr + bias;
        if (ph[i].p_filesz > ph[i].p_memsz || ph[i].p_offset + ph[i].p_filesz > ip->size ||
            va >= USER_TOP || ph[i].p_memsz > USER_TOP - va)
            return -ENOEXEC;
        int prot = ((ph[i].p_flags & PF_R) ? PROT_READ : 0) |
                   ((ph[i].p_flags & PF_W) ? PROT_WRITE : 0) |
                   ((ph[i].p_flags & PF_X) ? PROT_EXEC : 0);
        /* Segments may share a page at their ends: as with mmap, the later
           one replaces the earlier's pages there (its file bytes are the
           same ones). */
        uint64_t lo = PAGE_ROUND_DOWN(va), hi = PAGE_ROUND_UP(va + ph[i].p_memsz);
        uvm_remove(p, lo, hi);
        if (lo < hi && uvm_add(p, lo, hi, prot) < 0)
            return -ENOMEM;
        int r = load_segment(p, ip, &ph[i], va);
        if (r < 0)
            return r;
        if (!out->phdr && eh.e_phoff >= ph[i].p_offset && eh.e_phoff < ph[i].p_offset + ph[i].p_filesz)
            out->phdr = va + (eh.e_phoff - ph[i].p_offset);
        if (va + ph[i].p_memsz > out->end)
            out->end = va + ph[i].p_memsz;
    }
    out->entry = eh.e_entry + bias;
    out->phnum = eh.e_phnum;
    out->bias = bias;
    return 0;
}

int elf_exec(struct proc *p, struct inode *ip, char *const argv[], char *const envp[],
             uint64_t *entry, uint64_t *user_rsp)
{
    struct loaded prog, interp;
    int r = load_image(p, ip, PIE_BASE, &prog);
    if (r < 0)
        return r;
    uint64_t start = prog.entry, interp_base = 0;
    if (prog.interp[0]) {
        struct inode *iip;
        if (fs_lookup(fs_root(), prog.interp, &iip) < 0)
            return -ENOENT;
        r = load_image(p, iip, INTERP_BASE, &interp);
        if (r < 0)
            return r;
        if (interp.interp[0])
            return -ELIBBAD;
        start = interp.entry;
        interp_base = interp.bias;
    }
    uint64_t phdr_va = prog.phdr, end = prog.end;
    struct { uint16_t e_phnum; uint64_t e_entry; } eh = { (uint16_t)prog.phnum, prog.entry };

    /* the heap starts empty right after the image; brk() grows the region */
    p->mm->brk = PAGE_ROUND_UP(end);
    p->mm->heap = uvm_new(p, p->mm->brk, p->mm->brk, PROT_READ | PROT_WRITE);   /* empty until brk() */
    if (!p->mm->heap)
        return -ENOMEM;
    p->mm->mmap_next = USER_STACK_TOP - USER_STACK_SIZE - PAGE_SIZE;

    if (uvm_add(p, USER_STACK_TOP - USER_STACK_SIZE, USER_STACK_TOP, PROT_READ | PROT_WRITE) < 0)
        return -ENOMEM;

    /* strings at the top: envp, argv, then 16 bytes for AT_RANDOM */
    int argc = 0, envc = 0;
    while (argv && argv[argc])
        argc++;
    while (envp && envp[envc])
        envc++;
    uint64_t *vec = kmalloc(((size_t)argc + (size_t)envc + 2) * 8);
    if (!vec)
        return -ENOMEM;
    uint64_t *argv_va = vec, *envp_va = vec + argc + 1;
    uint64_t sp = USER_STACK_TOP;
    r = 0;
    for (int i = envc - 1; i >= 0 && r == 0; i--) {
        size_t n = strlen(envp[i]) + 1;
        sp -= n;
        r = copy_out(p, sp, envp[i], n);
        envp_va[i] = sp;
    }
    for (int i = argc - 1; i >= 0 && r == 0; i--) {
        size_t n = strlen(argv[i]) + 1;
        sp -= n;
        r = copy_out(p, sp, argv[i], n);
        argv_va[i] = sp;
    }
    argv_va[argc] = 0;
    envp_va[envc] = 0;
    static const char random_bytes[16] = "gibux-not-rando";   /* no entropy source yet */
    sp -= 16;
    if (r == 0)
        r = copy_out(p, sp, random_bytes, 16);
    uint64_t random_va = sp;

    uint64_t auxv[] = {
        AT_PHDR, phdr_va, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, eh.e_phnum,
        AT_PAGESZ, PAGE_SIZE, AT_ENTRY, eh.e_entry, AT_BASE, interp_base,
        AT_UID, 0, AT_EUID, 0, AT_GID, 0, AT_EGID, 0,
        AT_RANDOM, random_va, AT_EXECFN, argc ? argv_va[0] : 0,
        AT_NULL, 0,
    };
    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + sizeof auxv / 8;
    sp = (sp - words * 8) & ~15UL;      /* argc ends up 16-byte aligned */

    uint64_t v = (uint64_t)argc;
    if (r == 0)
        r = copy_out(p, sp, &v, 8);
    if (r == 0)
        r = copy_out(p, sp + 8, argv_va, ((size_t)argc + 1) * 8);
    if (r == 0)
        r = copy_out(p, sp + 8 + ((size_t)argc + 1) * 8, envp_va, ((size_t)envc + 1) * 8);
    if (r == 0)
        r = copy_out(p, sp + 8 + ((size_t)argc + envc + 2) * 8, auxv, sizeof auxv);
    kfree(vec);
    if (r < 0)
        return -E2BIG;

    *entry = start;
    *user_rsp = sp;
    return 0;
}
