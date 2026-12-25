/* Rainyday: load an ELF64 executable (fixed or PIE; with PT_INTERP, its
   dynamic linker too) and build its initial stack, the way Linux's
   binfmt_elf does. */
#include <stdint.h>
#include "random.h"
#include "proc.h"
#include "vdso.h"
#include "cred.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "uabi.h"

#define EI_NIDENT 16
#define ET_EXEC   2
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

#ifdef USER_ILP32
/* a 32-bit program's headers: read as they are in the file, then widened */
typedef struct {
    unsigned char e_ident[EI_NIDENT];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint32_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} file_ehdr;
typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} file_phdr;
_Static_assert(sizeof(file_ehdr) == 52 && sizeof(file_phdr) == 32, "ELF32");
#define FILE_CLASS 1

static int ehdr_in(struct inode *ip, Elf64_Ehdr *eh)
{
    file_ehdr f;
    if (fs_read(ip, 0, &f, sizeof f) != (long)sizeof f)
        return -1;
    memset(eh, 0, sizeof *eh);
    memcpy(eh->e_ident, f.e_ident, EI_NIDENT);
    eh->e_type = f.e_type;
    eh->e_machine = f.e_machine;
    eh->e_entry = f.e_entry;
    eh->e_phoff = f.e_phoff;
    eh->e_flags = f.e_flags;
    eh->e_phentsize = f.e_phentsize;
    eh->e_phnum = f.e_phnum;
    return 0;
}

static int phdrs_in(struct inode *ip, const Elf64_Ehdr *eh, Elf64_Phdr *ph)
{
    file_phdr f[MAX_PHDRS];
    long n = (long)(eh->e_phnum * sizeof f[0]);
    if (fs_read(ip, eh->e_phoff, f, (uint64_t)n) != n)
        return -1;
    for (int i = 0; i < eh->e_phnum; i++)
        ph[i] = (Elf64_Phdr){ f[i].p_type, f[i].p_flags, f[i].p_offset, f[i].p_vaddr, f[i].p_paddr,
                              f[i].p_filesz, f[i].p_memsz, f[i].p_align };
    return 0;
}
#else
typedef Elf64_Phdr file_phdr;
#define FILE_CLASS 2

static int ehdr_in(struct inode *ip, Elf64_Ehdr *eh)
{
    return fs_read(ip, 0, eh, sizeof *eh) == (long)sizeof *eh ? 0 : -1;
}

static int phdrs_in(struct inode *ip, const Elf64_Ehdr *eh, Elf64_Phdr *ph)
{
    long n = (long)(eh->e_phnum * sizeof *ph);
    return fs_read(ip, eh->e_phoff, ph, (uint64_t)n) == n ? 0 : -1;
}
#endif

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
#define AT_SYSINFO_EHDR 33
#define AT_IGNORE 1
#define AT_EXECFN 31
#define AT_FLAGS  8
#define AT_PLATFORM 15
#ifndef ARCH_PLATFORM
#define ARCH_PLATFORM ARCH_MACHINE
#endif
#define AT_HWCAP  16
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_HWCAP2 26
#ifndef ARCH_HWCAP2                     /* (an arch's asm/layout.h: more of the CPU's features, more entries) */
#define ARCH_HWCAP2 0
#endif
#define AT_MINSIGSTKSZ 51

/* Copy n bytes to user address va of p, faulting pages in as needed,
   whatever the region allows (a read-only segment's bytes too). As a
   debugger's write (uvm_access, force): a page shared with anyone (the
   zero page, a file's cached page) is copied first, never written in
   place (ticket 0107). */
static int copy_out(struct proc *p, uint64_t va, const void *src, size_t n)
{
    if (!n)
        return 0;
    long r = uvm_access(p, p->mm, va, (void *)src, n, 1, 1);
    return r == (long)n ? 0 : -EFAULT;
}

/* n of the kernel's 64-bit words to va as the program's words */
static int words_out(struct proc *p, uint64_t va, const uint64_t *v, size_t n)
{
#ifdef USER_ILP32
    uint32_t w[32];
    for (size_t i = 0, k; i < n; i += k) {
        for (k = 0; k < 32 && i + k < n; k++)
            w[k] = (uint32_t)v[i + k];
        int r = copy_out(p, va + i * 4, w, k * 4);
        if (r < 0)
            return r;
    }
    return 0;
#else
    return copy_out(p, va, v, n * 8);
#endif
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

/* A segment's file bytes into place. Where the file can lend its pages
   and the segment lies at the same place in a page as in the file (as a
   linker lays it out), the region is the file's, as mmap would make it:
   pages come in from the page cache on first touch, and a writable
   segment's are copied when written. Only the page where the file bytes
   end and the bss begins is made now, zeros after the bytes. The bss
   pages beyond are a region of their own. Anything else is copied in. */
static int load_segment(struct proc *p, struct inode *ip, const Elf64_Phdr *ph, uint64_t va)
{
    uint64_t lo = PAGE_ROUND_DOWN(va);
    uint64_t file_lo = ph->p_offset - (va - lo);
    int lazy = ph->p_filesz && !ip->gen && (ip->ops ? ip->ops->getpage != 0 : ip->pages != 0) &&
               (ph->p_offset & (PAGE_SIZE - 1)) == (va & (PAGE_SIZE - 1));
    if (!lazy)
        return load_bytes(p, ip, ph->p_offset, va, ph->p_filesz) < 0 ? -EIO : 0;
    uint64_t end = va + ph->p_filesz;           /* the file bytes end here */
    uint64_t file_end = PAGE_ROUND_UP(end);
    uint64_t hi = PAGE_ROUND_UP(va + ph->p_memsz);
    if (file_end < hi && uvm_split(p, file_end, hi) < 0)
        return -ENOMEM;
    struct vma *v = uvm_find(p, lo);
    v->ip = ip;
    v->off = file_lo;
    inode_hold(ip);
    if (ph->p_memsz > ph->p_filesz && (end & (PAGE_SIZE - 1))) {
        uint64_t page = PAGE_ROUND_DOWN(end);
        uint64_t pa = frame_alloc_at(page);     /* zeroed */
        if (!pa)
            return -ENOMEM;
        uint64_t n = end - page;
        if (fs_read(ip, file_lo + (page - lo), P2V(pa), n) != (long)n) {
            frame_free(pa);
            return -EIO;
        }
        if (uvm_install(p, page, pa, (ph->p_flags & PF_W) != 0) < 0) {
            frame_free(pa);
            return -ENOMEM;
        }
    }
    return 0;
}

#define ET_DYN      3
#define PT_PHDR     6
#define PT_GNU_STACK 0x6474e551         /* its flags: PF_X, an executable stack */
#ifdef ARCH_PIE_BASE
#define PIE_BASE    ((uint64_t)ARCH_PIE_BASE)   /* where a position-independent program goes */
#define ASLR_BITS   ARCH_ASLR_BITS      /* pages it, and the mmap area, move by */
#else
#define PIE_BASE    0x0000555555554000UL
#define ASLR_BITS   28
#endif
#ifndef ARCH_STACK_BITS                 /* pages the stack's top moves by */
#define ARCH_STACK_BITS 22
#endif
#define AT_BASE     7
#define ADDR_NO_RANDOMIZE 0x0040000         /* personality(2): this process's layout fixed */

/* Address space layout randomization, as Linux does it on x86-64 (with
   /proc/sys/kernel/randomize_va_space: 0 off, 1 the stack, the mmap area
   and a position-independent program's base, 2 the heap's start too):
   the stack's top moves by up to 16 GiB and its first byte within 8 KiB,
   the mmap area (and the dynamic linker at its top) by up to 1 TiB below
   the stack, the program by up to 1 TiB above its usual base, the heap by
   up to 32 MiB after the program. (A smaller address space moves less:
   ASLR_BITS.) */
int randomize_va_space = 2;

static uint64_t rnd_pages(int bits)
{
    return (random_u64() & ((1ULL << bits) - 1)) << 12;
}

/* the extent of an image's PT_LOAD segments, and their largest alignment */
struct span {
    uint64_t lo, hi, align;
};

struct loaded {
    uint64_t entry, phdr, phnum, bias, end;
    int exec_stack;                     /* PT_GNU_STACK with PF_X (Linux: no header, no PF_X: not) */
    char interp[128];
};

/* Map the PT_LOAD segments of ip into p at bias (ET_DYN) or as linked. */
static int read_headers(struct inode *ip, Elf64_Ehdr *eh, Elf64_Phdr *ph)
{
    if (ehdr_in(ip, eh) < 0 ||
        memcmp(eh->e_ident, "\177ELF", 4) != 0 || eh->e_ident[4] != FILE_CLASS || eh->e_ident[5] != (CPU_BIG_ENDIAN ? 2 : 1) ||
        eh->e_machine != ELF_MACHINE)
        return -ENOEXEC;
    if ((eh->e_type != ET_EXEC && eh->e_type != ET_DYN) || eh->e_phnum > MAX_PHDRS ||
        eh->e_phentsize != sizeof(file_phdr))
        return -ENOEXEC;
    return phdrs_in(ip, eh, ph) < 0 ? -ENOEXEC : 0;
}

static void image_span(const Elf64_Ehdr *eh, const Elf64_Phdr *ph, struct span *s)
{
    s->lo = ~0ULL;
    s->hi = 0;
    s->align = PAGE_SIZE;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        if (ph[i].p_vaddr < s->lo)
            s->lo = ph[i].p_vaddr;
        if (ph[i].p_vaddr + ph[i].p_memsz > s->hi)
            s->hi = ph[i].p_vaddr + ph[i].p_memsz;
        /* (a power of two, and not absurd) */
        if (ph[i].p_align > s->align && !(ph[i].p_align & (ph[i].p_align - 1)) &&
            ph[i].p_align <= (1UL << 30))
            s->align = ph[i].p_align;
    }
    if (s->lo > s->hi)
        s->lo = s->hi = 0;
    s->lo = PAGE_ROUND_DOWN(s->lo);
    s->hi = PAGE_ROUND_UP(s->hi);
}

/* where an ET_DYN image goes: at dyn_base plus rnd, or (top) ending below
   dyn_base; either way aligned as its segments ask */
static uint64_t dyn_bias(struct inode *ip, uint64_t dyn_base, uint64_t rnd, int top)
{
    Elf64_Ehdr eh;
    Elf64_Phdr ph[MAX_PHDRS];
    struct span s;
    if (read_headers(ip, &eh, ph) < 0)
        return dyn_base;
    image_span(&eh, ph, &s);
    uint64_t at = top ? dyn_base - (s.hi - s.lo) - rnd : dyn_base + rnd;
    return (at & ~(s.align - 1)) - s.lo;
}

static int load_image(struct proc *p, struct inode *ip, uint64_t dyn_base, struct loaded *out)
{
    Elf64_Ehdr eh;
    Elf64_Phdr ph[MAX_PHDRS];
    int r = read_headers(ip, &eh, ph);
    if (r < 0)
        return r;

    uint64_t bias = eh.e_type == ET_DYN ? dyn_base : 0;
    out->interp[0] = 0;
    out->phdr = 0;
    out->end = 0;
    out->exec_stack = 0;
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            if (ph[i].p_filesz == 0 || ph[i].p_filesz >= sizeof out->interp ||
                fs_read(ip, ph[i].p_offset, out->interp, ph[i].p_filesz) != (long)ph[i].p_filesz)
                return -ENOEXEC;
            out->interp[ph[i].p_filesz] = 0;
        } else if (ph[i].p_type == PT_GNU_STACK) {
            out->exec_stack = (ph[i].p_flags & PF_X) != 0;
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
        if (lo < hi && !uvm_low_ok(lo))
            return -EPERM;              /* (a segment below vm.mmap_min_addr) */
        uvm_remove(p, lo, hi);
        if (lo < hi && uvm_add(p, lo, hi, prot) < 0)
            return -ENOMEM;
        r = load_segment(p, ip, &ph[i], va);
        if (r < 0)
            return r;
        if (!out->phdr && eh.e_phoff >= ph[i].p_offset && eh.e_phoff < ph[i].p_offset + ph[i].p_filesz)
            out->phdr = va + (eh.e_phoff - ph[i].p_offset);
        if (va + ph[i].p_memsz > out->end)
            out->end = va + ph[i].p_memsz;
    }
    out->entry = eh.e_entry + bias;
    if (out->entry >= USER_TOP)
        return -ENOEXEC;                /* (a return there would fault in the kernel) */
    out->phnum = eh.e_phnum;
    out->bias = bias;
    return 0;
}

int elf_exec(struct proc *p, struct inode *ip, const char *execfn, char *const argv[],
             char *const envp[], uint64_t *entry, uint64_t *user_rsp)
{
    struct loaded prog, interp;
    int rnd = randomize_va_space > 0 && !(p->personality & ADDR_NO_RANDOMIZE);
    uint64_t stack_top = USER_STACK_TOP - (rnd ? rnd_pages(ARCH_STACK_BITS) : 0);
    uint64_t mmap_top = stack_top - USER_STACK_SIZE - PAGE_SIZE - (rnd ? rnd_pages(ASLR_BITS) : 0);
    int r = load_image(p, ip, dyn_bias(ip, PIE_BASE, rnd ? rnd_pages(ASLR_BITS) : 0, 0), &prog);
    if (r < 0)
        return r;
    uint64_t start = prog.entry, interp_base = 0;
    if (prog.interp[0]) {
        /* the dynamic linker runs too: a file the caller may run, as the
           program itself (a program names any file here, a root's own too) */
        struct inode *iip;
        struct mount *im;
        if ((r = find_exec(p->cwd, prog.interp, &iip, &im)) < 0)
            return r;
        if (iip->writers > 0)
            return -ETXTBSY;
        if (may(iip, 4) < 0)
            p->exec_gains |= EXEC_UNREAD;       /* (not to be seen by the caller either: do_exec) */
        /* the dynamic linker at the top of the mmap area, as if mapped */
        uint64_t at = dyn_bias(iip, mmap_top, 0, 1);
        r = load_image(p, iip, at, &interp);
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
    p->mm->brk = PAGE_ROUND_UP(end) + (rnd && randomize_va_space > 1 ? rnd_pages(13) : 0);
    p->mm->heap = uvm_new(p, p->mm->brk, p->mm->brk, PROT_READ | PROT_WRITE);   /* empty until brk() */
    if (!p->mm->heap)
        return -ENOMEM;
    p->mm->mmap_base = mmap_top;     /* (the search for a gap steps over the linker) */
    p->mm->stack_top = stack_top;
    uint64_t vdso = vdso_map(p);        /* (0: none; AT_IGNORE then) */

    /* the stack runs code only if the program's PT_GNU_STACK says so, or
       READ_IMPLIES_EXEC (as Linux on x86-64; ticket 0061) */
    int stack_prot = PROT_READ | PROT_WRITE |
                     (prog.exec_stack || (p->personality & READ_IMPLIES_EXEC) ? PROT_EXEC : 0);
    if (uvm_add(p, stack_top - USER_STACK_SIZE, stack_top, stack_prot) < 0)
        return -ENOMEM;

    /* strings at the top: the path exec was given (AT_EXECFN), envp, argv,
       then 16 bytes for AT_RANDOM */
    int argc = 0, envc = 0;
    while (argv && argv[argc])
        argc++;
    while (envp && envp[envc])
        envc++;
    uint64_t *vec = kmalloc(((size_t)argc + (size_t)envc + 2) * 8);
    if (!vec)
        return -ENOMEM;
    uint64_t *argv_va = vec, *envp_va = vec + argc + 1;
    uint64_t sp = stack_top - 8;
    size_t fn_len = strlen(execfn) + 1;
    sp -= fn_len;
    r = copy_out(p, sp, execfn, fn_len);
    uint64_t execfn_va = sp;
    for (int i = envc - 1; i >= 0 && r == 0; i--) {
        size_t n = strlen(envp[i]) + 1;
        sp -= n;
        r = copy_out(p, sp, envp[i], n);
        envp_va[i] = sp;
    }
    p->mm->env_start = sp;
    p->mm->env_end = execfn_va;
    for (int i = argc - 1; i >= 0 && r == 0; i--) {
        size_t n = strlen(argv[i]) + 1;
        sp -= n;
        r = copy_out(p, sp, argv[i], n);
        argv_va[i] = sp;
    }
    p->mm->arg_start = sp;
    p->mm->arg_end = p->mm->env_start;
    argv_va[argc] = 0;
    envp_va[envc] = 0;
    if (rnd)                            /* where in its page the stack starts */
        sp = (sp - random_u64() % 8192) & ~15UL;
    uint8_t seed[16];                   /* AT_RANDOM: libc's stack guard and pointer guard */
    random_bytes(seed, sizeof seed);
    sp -= 16;
    if (r == 0)
        r = copy_out(p, sp, seed, 16);
    uint64_t random_va = sp;
    sp -= 8;                            /* (room for "x86_64", "xtensa") */
    if (r == 0)
        r = copy_out(p, sp, ARCH_PLATFORM, sizeof ARCH_PLATFORM);
    uint64_t platform_va = sp;

    uint64_t auxv[] = {
        AT_PHDR, phdr_va, AT_PHENT, sizeof(file_phdr), AT_PHNUM, eh.e_phnum,
        AT_PAGESZ, PAGE_SIZE, AT_ENTRY, eh.e_entry, AT_BASE, interp_base,
        AT_FLAGS, 0, AT_HWCAP, arch_hwcap(), AT_HWCAP2, ARCH_HWCAP2, AT_CLKTCK, HZ,
        AT_PLATFORM, platform_va, AT_MINSIGSTKSZ, signal_frame_size(),
        /* the ids and AT_SECURE: filled in once exec has settled them */
        AT_UID, p->uid, AT_EUID, p->euid, AT_GID, p->gid, AT_EGID, p->egid, AT_SECURE, 0,
        AT_RANDOM, random_va, AT_EXECFN, execfn_va,
        vdso ? AT_SYSINFO_EHDR : AT_IGNORE, vdso,
#ifdef ARCH_AUXV
        ARCH_AUXV
#endif
        AT_NULL, 0,
    };
    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + sizeof auxv / 8;
    sp = (sp - words * UWORD) & ~15UL;  /* argc ends up 16-byte aligned */

    uint64_t v = (uint64_t)argc;
    if (r == 0)
        r = words_out(p, sp, &v, 1);
    if (r == 0)
        r = words_out(p, sp + UWORD, argv_va, (size_t)argc + 1);
    if (r == 0)
        r = words_out(p, sp + ((size_t)argc + 2) * UWORD, envp_va, (size_t)envc + 1);
    p->auxv_va = sp + ((size_t)argc + envc + 3) * UWORD;
    _Static_assert(sizeof auxv <= sizeof p->mm->auxv, "saved auxv");
    memcpy(p->mm->auxv, auxv, sizeof auxv);
    p->mm->auxv_words = (int)(sizeof auxv / 8);
    if (r == 0)
        r = words_out(p, p->auxv_va, auxv, sizeof auxv / 8);
    kfree(vec);
    if (r < 0)
        return -E2BIG;

    *entry = start;
    *user_rsp = sp;
    return 0;
}

/* exec has settled the credentials (set-user-id, capabilities): the new
   image's auxiliary vector says so */
void elf_auxv_creds(struct proc *p, int secure)
{
    /* the copy on the new stack (p is current, in its new image): each
       entry read in, a changed value written back */
    for (uint64_t va = p->auxv_va; va; va += 2 * UWORD) {
        uint8_t w[2 * UWORD];
        if (copy_from_user(w, va, sizeof w))
            break;
        uint64_t a[2] = { get_word(w), get_word(w + UWORD) };
        if (a[0] == AT_NULL)
            break;
        switch (a[0]) {
        case AT_UID:    a[1] = p->uid; break;
        case AT_EUID:   a[1] = p->euid; break;
        case AT_GID:    a[1] = p->gid; break;
        case AT_EGID:   a[1] = p->egid; break;
        case AT_SECURE: a[1] = (uint64_t)secure; break;
        default:        continue;
        }
        put_word(w, a[1]);
        if (copy_to_user(va + UWORD, w, UWORD))
            break;
    }
    for (int i = 0; i + 1 < p->mm->auxv_words; i += 2) {
        uint64_t *a = &p->mm->auxv[i];
        switch (a[0]) {
        case AT_UID:    a[1] = p->uid; break;
        case AT_EUID:   a[1] = p->euid; break;
        case AT_GID:    a[1] = p->gid; break;
        case AT_EGID:   a[1] = p->egid; break;
        case AT_SECURE: a[1] = (uint64_t)secure; break;
        }
    }
    p->auxv_va = 0;
}
