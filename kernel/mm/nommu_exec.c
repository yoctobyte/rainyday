/* Rainyday: program loading without an MMU (tickets 0005, 0014). A program is
 * a 32-bit position-independent ELF executable (ET_DYN: gcc -fPIE -pie,
 * no dynamic linker) whose relocations are all relative. It is copied
 * into one block of RAM, its relative relocations are applied at the
 * block's address, and its stack is a block of its own; the initial stack
 * is Linux's (argc, argv, envp, the auxiliary vector) in 32-bit words.
 * Running code in place from flash, without the copy, is the next step
 * (ticket 0014, stage 3).
 *
 * A program linked at fixed addresses (ET_EXEC) needs the arch's user
 * window (ARCH_USER_WINDOW: the S3's cache MMU, arch/xtensa/window.c):
 * its read-only segments are the file's own pages in flash when the
 * initramfs left them there 64 KiB-aligned (mkcpio.py --page-align), so
 * its code runs in place and every process running it shares it; its
 * writable ones are pages of its own. Nothing is relocated.
 *
 * The image goes to the arch's bulk memory when it has some (the S3's
 * PSRAM), else to RAM. Code may run at another address than it is
 * written (arch_code_addr: the S3 runs SRAM and PSRAM through its
 * instruction bus): addresses in the program's executable segments are
 * given that address (the entry, relocated words pointing into code), and
 * once relocated the code is published there (arch_code_sync). The program
 * keeps code and data in separate segments and reads nothing in its code
 * segment but literals (l32r), all words (tests/xtensa/prog.ld).
 */
#include <stdint.h>
#include "../proc.h"
#include "../mm.h"
#include "../fs.h"
#include "../errno.h"
#include "../random.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#ifdef ARCH_USER_WINDOW
#include "../window.h"
#endif

typedef struct {
    unsigned char e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf32_Ehdr;

typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} Elf32_Phdr;

typedef struct {
    uint32_t r_offset, r_info;
    int32_t r_addend;
} Elf32_Rela;

#define ET_EXEC      2
#define ET_DYN       3
#define PT_LOAD      1
#define PT_DYNAMIC   2
#define PT_INTERP    3
#define PT_GNU_STACK 0x6474E551
#define DT_NULL      0
#define DT_RELA      7
#define DT_RELASZ    8
#define DT_RELAENT   9
#define DT_TEXTREL   22
#define R_RELATIVE   5                  /* R_XTENSA_RELATIVE: += the load address + addend */
#define MAX_PHDRS    16
#define PF_X         1
#define PF_W         2

#define AT_NULL   0
#define AT_PHDR   3
#define AT_PHENT  4
#define AT_PHNUM  5
#define AT_PAGESZ 6
#define AT_BASE   7
#define AT_FLAGS  8
#define AT_ENTRY  9
#define AT_UID    11
#define AT_EUID   12
#define AT_GID    13
#define AT_EGID   14
#define AT_PLATFORM 15
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_EXECFN 31
#define AT_MINSIGSTKSZ 51

/* a block for a process, a region of its own, zeroed: from the arch's
   bulk memory if bulk and it has some, else RAM */
static uint32_t region_block(struct proc *p, uint32_t bytes, int prot, int bulk)
{
    uint64_t pages = PAGE_ROUND_UP(bytes) / PAGE_SIZE;
    uint32_t va = bulk ? arch_bulk_alloc((uint32_t)(pages * PAGE_SIZE)) : 0;
    if (!va) {
        uint64_t pa = frames_alloc_contig(pages, PAGE_SIZE);
        if (!pa)
            return 0;
        va = (uint32_t)(unsigned long)P2V(pa);
    }
    if (uvm_add(p, va, va + pages * PAGE_SIZE, prot) < 0) {
        if (!arch_bulk_free(va, (uint32_t)(pages * PAGE_SIZE)))
            for (uint64_t i = 0; i < pages; i++)
                frame_free(V2P((void *)(unsigned long)va) + i * PAGE_SIZE);
        return 0;
    }
    return va;
}

/* relative relocations through the program's dynamic section; anything
   else needs a dynamic linker, which a no-MMU program does not have */
/* where the program's address a is, for running (code) or for reading */
static uint32_t place(uint32_t base, const Elf32_Phdr *ph, int n, uint32_t a)
{
    for (int i = 0; i < n; i++)
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X) &&
            a >= ph[i].p_vaddr && a < ph[i].p_vaddr + ph[i].p_memsz)
            return arch_code_addr(a + base);
    return a + base;
}

static int relocate(uint32_t base, const Elf32_Phdr *ph, int nph, const Elf32_Phdr *dyn,
                    uint32_t lo, uint32_t hi)
{
    if (!dyn)
        return 0;
    uint32_t rela = 0, relasz = 0, relaent = sizeof(Elf32_Rela);
    for (const int32_t *d = (const int32_t *)(unsigned long)(base + dyn->p_vaddr);
         (const char *)(d + 2) <= (const char *)(unsigned long)(base + dyn->p_vaddr + dyn->p_filesz) && d[0] != DT_NULL;
         d += 2) {
        if (d[0] == DT_RELA)
            rela = (uint32_t)d[1];
        else if (d[0] == DT_RELASZ)
            relasz = (uint32_t)d[1];
        else if (d[0] == DT_RELAENT)
            relaent = (uint32_t)d[1];
    }
    if (!relasz)
        return 0;
    if (relaent != sizeof(Elf32_Rela) || rela < lo || rela > hi || relasz > hi - rela)
        return -ENOEXEC;                /* (no 32-bit wrap: 0032) */
    const Elf32_Rela *r = (const Elf32_Rela *)(unsigned long)(base + rela);
    for (uint32_t i = 0; i < relasz / sizeof *r; i++) {
        if ((r[i].r_info & 0xFF) != R_RELATIVE || r[i].r_offset < lo || hi < 4 || r[i].r_offset > hi - 4 ||
            (r[i].r_offset & 3))
            return -ENOEXEC;
        uint32_t *w = (uint32_t *)(unsigned long)(base + r[i].r_offset);
        *w = place(base, ph, nph, *w + (uint32_t)r[i].r_addend);
    }
    return 0;
}

#ifdef ARCH_USER_WINDOW
/* the flash page (64 KiB) holding the file's bytes from off, if the file
   is still the initramfs's in-place copy and they start one: the kernel's
   address of it, else 0 */
static uint32_t in_flash(struct inode *ip, uint32_t off)
{
    uint64_t pa;
    if (!ip->rom || (off & (WIN_PAGE - 1)) || off >= ip->size ||
        fs_page(ip, off / PAGE_SIZE, &pa, 0) < 0 || !pa || frame_is_ram(pa))
        return 0;
    uint32_t kva = (uint32_t)(unsigned long)P2V(pa);
    return kva & (WIN_PAGE - 1) ? 0 : kva;
}

/* a program linked in the user window: each loadable segment's pages are
   window entries, a read-only one's the file's in flash when it can be
   (else a copy), a writable one's its own. *phdr: the program headers
   where the program can read them (the data view); *end: past its data. */
static int load_fixed(struct proc *p, struct inode *ip, const Elf32_Ehdr *eh, const Elf32_Phdr *ph,
                      uint32_t *phdr, uint32_t *end)
{
    struct window *w = window_new();
    if (!w)
        return -ENOMEM;
    p->mm->win = w;                     /* (it goes with the mm) */
    *phdr = 0;
    *end = WIN_DATA;
    for (int s = 0; s < eh->e_phnum; s++) {
        const Elf32_Phdr *g = &ph[s];
        if (g->p_type != PT_LOAD || !g->p_memsz)
            continue;
        uint32_t va = g->p_vaddr, last = va + g->p_memsz - 1;
        int first = window_index(va), lasti = window_index(last);
        int writable = (g->p_flags & PF_W) != 0, ibus = va >= WIN_IBUS;
        if (first < 0 || lasti < first || (last >= WIN_IBUS) != ibus || (writable && ibus) ||
            g->p_filesz > g->p_memsz ||
            g->p_offset + g->p_filesz < g->p_offset || g->p_offset + g->p_filesz > ip->size)
            return -ENOEXEC;
        uint32_t pbase = va & ~(WIN_PAGE - 1);
        for (int k = first; k <= lasti; k++) {
            uint32_t pva = pbase + (uint32_t)(k - first) * WIN_PAGE;
            uint32_t kva = 0;
            if (!writable && g->p_filesz == g->p_memsz && (pva >= va || va - pva <= g->p_offset))
                kva = in_flash(ip, g->p_offset + (pva - va));  /* (the file offset at pva) */
            if (kva) {
                if (window_map_kernel_page(w, k, kva) < 0)
                    return -ENOEXEC;
                continue;
            }
            kva = window_map_new_page(w, k);
            if (!kva)
                return -ENOMEM;
            uint32_t lo = pva > va ? pva : va;
            uint32_t hi = pva + WIN_PAGE < va + g->p_filesz ? pva + WIN_PAGE : va + g->p_filesz;
            if (lo < hi && fs_read(ip, g->p_offset + (lo - va), (void *)(unsigned long)(kva + (lo - pva)),
                                   hi - lo) != (long)(hi - lo))
                return -EIO;
        }
        int prot = PROT_READ | (writable ? PROT_WRITE : 0) | (g->p_flags & PF_X ? PROT_EXEC : 0);
        if (uvm_add(p, PAGE_ROUND_DOWN(va), PAGE_ROUND_UP(last + 1), prot) < 0)
            return -ENOMEM;
        if (eh->e_phoff >= g->p_offset && eh->e_phoff + eh->e_phnum * sizeof *ph <= g->p_offset + g->p_filesz)
            *phdr = va + (eh->e_phoff - g->p_offset) - (ibus ? WIN_IBUS - WIN_DBUS : 0);
        if (writable && last + 1 > *end)
            *end = last + 1;
    }
    return 0;
}
#endif

int elf_exec(struct proc *p, struct inode *ip, const char *execfn, char *const argv[],
             char *const envp[], uint64_t *entry, uint64_t *user_rsp)
{
    Elf32_Ehdr eh;
    Elf32_Phdr ph[MAX_PHDRS];
    if (fs_read(ip, 0, &eh, sizeof eh) != (long)sizeof eh ||
        memcmp(eh.e_ident, "\177ELF", 4) != 0 || eh.e_ident[4] != 1 ||
        eh.e_machine != ELF_MACHINE || (eh.e_type != ET_DYN && eh.e_type != ET_EXEC) ||
        eh.e_phnum > MAX_PHDRS || eh.e_phentsize != sizeof(Elf32_Phdr))
        return -ENOEXEC;
    long phbytes = (long)(eh.e_phnum * sizeof(Elf32_Phdr));
    if (fs_read(ip, eh.e_phoff, ph, (uint64_t)phbytes) != phbytes)
        return -ENOEXEC;
    for (int i = 0; i < eh.e_phnum; i++)
        if (ph[i].p_type == PT_INTERP)
            return -ELIBBAD;            /* no dynamic linker here */
    uint32_t entry_va, phdr_va, heap;
    if (eh.e_type == ET_EXEC) {
#ifdef ARCH_USER_WINDOW
        uint32_t end;
        int r = load_fixed(p, ip, &eh, ph, &phdr_va, &end);
        if (r < 0)
            return r;
        entry_va = eh.e_entry;
        heap = (uint32_t)PAGE_ROUND_UP(end);
#else
        return -ENOEXEC;                /* (a fixed-address program cannot be placed) */
#endif
    } else {
        /* the span of the loadable segments, from the page of the lowest */
        uint32_t lo = 0xFFFFFFFFu, hi = 0, phdr = 0;
        const Elf32_Phdr *dyn = 0;
        for (int i = 0; i < eh.e_phnum; i++) {
            if (ph[i].p_type == PT_DYNAMIC)
                dyn = &ph[i];
            if (ph[i].p_type != PT_LOAD)
                continue;
            if (ph[i].p_filesz > ph[i].p_memsz || ph[i].p_vaddr + ph[i].p_memsz < ph[i].p_vaddr)
                return -ENOEXEC;
            if (ph[i].p_vaddr < lo)
                lo = ph[i].p_vaddr;
            if (ph[i].p_vaddr + ph[i].p_memsz > hi)
                hi = ph[i].p_vaddr + ph[i].p_memsz;
            if (eh.e_phoff >= ph[i].p_offset && eh.e_phoff + (uint32_t)phbytes <= ph[i].p_offset + ph[i].p_filesz)
                phdr = ph[i].p_vaddr + (eh.e_phoff - ph[i].p_offset);
        }
        lo = (uint32_t)PAGE_ROUND_DOWN(lo);
        if (hi <= lo || hi - lo > (64u << 20))
            return -ENOEXEC;
        uint32_t block = region_block(p, hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC, 1);
        if (!block)
            return -ENOMEM;
        uint32_t base = block - lo;         /* the program's addresses + base: where they are */
        for (int i = 0; i < eh.e_phnum; i++)
            if (ph[i].p_type == PT_LOAD && ph[i].p_filesz &&
                fs_read(ip, ph[i].p_offset, (void *)(unsigned long)(base + ph[i].p_vaddr), ph[i].p_filesz) !=
                    (long)ph[i].p_filesz)
                return -EIO;
        if (dyn && (dyn->p_vaddr < lo || dyn->p_vaddr + dyn->p_filesz > hi))
            return -ENOEXEC;
        int r = relocate(base, ph, eh.e_phnum, dyn, lo, hi);
        if (r < 0)
            return r;
        for (int i = 0; i < eh.e_phnum; i++)    /* the code, now final, to where it runs */
            if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X))
                arch_code_sync(base + ph[i].p_vaddr, ph[i].p_memsz);
        entry_va = place(base, ph, eh.e_phnum, eh.e_entry);
        phdr_va = phdr ? base + phdr : 0;
        heap = block + (uint32_t)PAGE_ROUND_UP(hi - lo);
    }
    /* the heap: empty, after the image (brk cannot grow it in place
       without an MMU: malloc uses mmap) */
    p->mm->brk = heap;
    p->mm->heap = uvm_new(p, p->mm->brk, p->mm->brk, PROT_READ | PROT_WRITE);
    if (!p->mm->heap)
        return -ENOMEM;

    /* the stack: the size PT_GNU_STACK asks (Linux FDPIC's rule), else
       USER_STACK_SIZE; in SRAM when a run of it is free, else in bulk
       memory. Its lowest words: the guard ustack_check looks at */
    uint32_t stack_size = USER_STACK_SIZE;
    for (int i = 0; i < eh.e_phnum; i++)
        if (ph[i].p_type == PT_GNU_STACK && ph[i].p_memsz)
            stack_size = (uint32_t)PAGE_ROUND_UP(ph[i].p_memsz);
    if (stack_size < 2 * PAGE_SIZE)
        stack_size = 2 * PAGE_SIZE;
    if (stack_size > (1u << 20))
        return -ENOMEM;
    uint32_t stack = region_block(p, stack_size, PROT_READ | PROT_WRITE, 0);
    if (!stack)
        stack = region_block(p, stack_size, PROT_READ | PROT_WRITE, 1);
    if (!stack)
        return -ENOMEM;
    uint32_t stack_top = stack + stack_size;
    for (int i = 0; i < USTACK_GUARD_WORDS; i++)
        ((uint32_t *)(unsigned long)stack)[i] = USTACK_GUARD;
    p->mm->stack_guard = stack;
    p->mm->stack_top = stack_top;
    p->mm->mmap_base = stack;

    /* strings at the top: the path exec was given, envp, argv; then 16
       random bytes and the platform */
    int argc = 0, envc = 0;
    while (argv && argv[argc])
        argc++;
    while (envp && envp[envc])
        envc++;
    uint32_t *vec = kmalloc(((size_t)argc + (size_t)envc + 2) * 4);
    if (!vec)
        return -ENOMEM;
    uint32_t *argv_va = vec, *envp_va = vec + argc + 1;
    char *sp = (char *)(unsigned long)stack_top - 4;
    size_t need = strlen(execfn) + 1 + 16 + sizeof ELF_PLATFORM + 64;
    for (int i = 0; i < argc; i++)
        need += strlen(argv[i]) + 1 + 4;
    for (int i = 0; i < envc; i++)
        need += strlen(envp[i]) + 1 + 4;
    need += 2 * 18 * 4;                 /* the auxiliary vector */
    if (need > stack_size / 2) {
        kfree(vec);
        return -E2BIG;
    }
    size_t n = strlen(execfn) + 1;
    sp -= n;
    memcpy(sp, execfn, n);
    uint32_t execfn_va = (uint32_t)(unsigned long)sp;
    for (int i = envc - 1; i >= 0; i--) {
        n = strlen(envp[i]) + 1;
        sp -= n;
        memcpy(sp, envp[i], n);
        envp_va[i] = (uint32_t)(unsigned long)sp;
    }
    p->mm->env_start = (uint32_t)(unsigned long)sp;
    p->mm->env_end = execfn_va;
    for (int i = argc - 1; i >= 0; i--) {
        n = strlen(argv[i]) + 1;
        sp -= n;
        memcpy(sp, argv[i], n);
        argv_va[i] = (uint32_t)(unsigned long)sp;
    }
    argv_va[argc] = 0;
    envp_va[envc] = 0;
    sp = (char *)((unsigned long)sp & ~3UL) - 16;
    random_bytes(sp, 16);
    uint32_t random_va = (uint32_t)(unsigned long)sp;
    sp -= sizeof ELF_PLATFORM;
    memcpy(sp, ELF_PLATFORM, sizeof ELF_PLATFORM);
    uint32_t platform_va = (uint32_t)(unsigned long)sp;

    uint32_t auxv[] = {
        AT_PHDR, phdr_va, AT_PHENT, sizeof(Elf32_Phdr), AT_PHNUM, eh.e_phnum,
        AT_PAGESZ, PAGE_SIZE, AT_ENTRY, entry_va, AT_BASE, 0, AT_FLAGS, 0,
        AT_CLKTCK, HZ, AT_PLATFORM, platform_va, AT_MINSIGSTKSZ, (uint32_t)signal_frame_size(),
        AT_UID, (uint32_t)p->uid, AT_EUID, (uint32_t)p->euid, AT_GID, (uint32_t)p->gid,
        AT_EGID, (uint32_t)p->egid, AT_SECURE, 0,
        AT_RANDOM, random_va, AT_EXECFN, execfn_va,
        AT_NULL, 0,
    };
    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + sizeof auxv / 4;
    uint32_t *w = (uint32_t *)(((unsigned long)sp - words * 4) & ~15UL);
    w[0] = (uint32_t)argc;
    memcpy(w + 1, argv_va, ((size_t)argc + 1) * 4);
    memcpy(w + 2 + argc, envp_va, ((size_t)envc + 1) * 4);
    memcpy(w + 3 + argc + envc, auxv, sizeof auxv);
    p->auxv_va = (uint64_t)(unsigned long)(w + 3 + argc + envc);
    for (size_t i = 0; i < sizeof auxv / 4 && i < sizeof p->mm->auxv / sizeof p->mm->auxv[0]; i++)
        p->mm->auxv[i] = auxv[i];
    p->mm->auxv_words = (int)(sizeof auxv / 4);
    kfree(vec);

    *entry = entry_va;
    *user_rsp = (uint64_t)(unsigned long)w;
    return 0;
}

/* exec has settled the credentials: the auxiliary vector says so */
void elf_auxv_creds(struct proc *p, int secure)
{
    if (!p->auxv_va)
        return;
    for (uint32_t *a = (uint32_t *)(unsigned long)p->auxv_va; a[0] != AT_NULL; a += 2) {
        switch (a[0]) {
        case AT_UID:    a[1] = (uint32_t)p->uid; break;
        case AT_EUID:   a[1] = (uint32_t)p->euid; break;
        case AT_GID:    a[1] = (uint32_t)p->gid; break;
        case AT_EGID:   a[1] = (uint32_t)p->egid; break;
        case AT_SECURE: a[1] = (uint32_t)secure; break;
        }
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
