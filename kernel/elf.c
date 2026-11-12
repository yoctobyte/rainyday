/* Gibux: load a static ELF64 executable and build its initial stack, the
   way Linux's binfmt_elf does for a program without PT_INTERP. */
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "kprintf.h"
#include "lib/string.h"

#define EI_NIDENT 16
#define ET_EXEC   2
#define EM_X86_64 62
#define PT_LOAD   1
#define PT_INTERP 3
#define PF_X 1
#define PF_W 2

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

/* Copy n bytes to user address va in address space pml4 (already mapped). */
static int copy_out(uint64_t pml4, uint64_t va, const void *src, size_t n)
{
    const char *s = src;
    while (n) {
        uint64_t pa = vm_lookup(pml4, va);
        if (!pa)
            return -1;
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

/* Map fresh zeroed pages over [lo, hi), keeping pages already mapped (two
   segments may share a page). */
static int map_range(uint64_t pml4, uint64_t lo, uint64_t hi, uint64_t flags)
{
    for (uint64_t va = PAGE_ROUND_DOWN(lo); va < hi; va += PAGE_SIZE) {
        if (vm_lookup(pml4, va))
            continue;
        uint64_t pa = frame_alloc();
        if (!pa || vm_map(pml4, va, pa, flags) < 0)
            return -1;
    }
    return 0;
}

int elf_exec(struct proc *p, const void *image, size_t size,
             char *const argv[], char *const envp[],
             uint64_t *entry, uint64_t *user_rsp)
{
    const Elf64_Ehdr *eh = image;
    if (size < sizeof *eh || memcmp(eh->e_ident, "\177ELF", 4) != 0 ||
        eh->e_ident[4] != 2 || eh->e_type != ET_EXEC || eh->e_machine != EM_X86_64) {
        kprintf("exec: not a static x86-64 ELF executable\n");
        return -1;
    }
    if (eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > size)
        return -1;

    const Elf64_Phdr *ph = (const Elf64_Phdr *)((const char *)image + eh->e_phoff);
    uint64_t phdr_va = 0, end = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            kprintf("exec: dynamically linked programs are not supported yet\n");
            return -1;
        }
        if (ph[i].p_type != PT_LOAD)
            continue;
        if (ph[i].p_offset + ph[i].p_filesz > size || ph[i].p_filesz > ph[i].p_memsz ||
            ph[i].p_vaddr + ph[i].p_memsz >= USER_TOP)
            return -1;
        uint64_t flags = PTE_U | ((ph[i].p_flags & PF_W) ? PTE_W : 0);
        if (map_range(p->pml4, ph[i].p_vaddr, ph[i].p_vaddr + ph[i].p_memsz, flags) < 0)
            return -1;
        if (copy_out(p->pml4, ph[i].p_vaddr, (const char *)image + ph[i].p_offset,
                     ph[i].p_filesz) < 0)
            return -1;
        /* the program headers, if this segment carries them */
        if (eh->e_phoff >= ph[i].p_offset && eh->e_phoff < ph[i].p_offset + ph[i].p_filesz)
            phdr_va = ph[i].p_vaddr + (eh->e_phoff - ph[i].p_offset);
        if (ph[i].p_vaddr + ph[i].p_memsz > end)
            end = ph[i].p_vaddr + ph[i].p_memsz;
    }
    p->brk_start = p->brk = PAGE_ROUND_UP(end);

    /* the stack, mapped whole for now */
    uint64_t stack_lo = USER_STACK_TOP - USER_STACK_SIZE;
    if (map_range(p->pml4, stack_lo, USER_STACK_TOP, PTE_U | PTE_W) < 0)
        return -1;

    /* strings at the top: envp, argv, then 16 bytes for AT_RANDOM */
    int argc = 0, envc = 0;
    while (argv && argv[argc])
        argc++;
    while (envp && envp[envc])
        envc++;
    if (argc > 64 || envc > 64)
        return -1;
    uint64_t sp = USER_STACK_TOP;
    uint64_t argv_va[64], envp_va[64];
    for (int i = envc - 1; i >= 0; i--) {
        size_t n = strlen(envp[i]) + 1;
        sp -= n;
        copy_out(p->pml4, sp, envp[i], n);
        envp_va[i] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        size_t n = strlen(argv[i]) + 1;
        sp -= n;
        copy_out(p->pml4, sp, argv[i], n);
        argv_va[i] = sp;
    }
    static const char random_bytes[] = "gibux-not-random";   /* no entropy source yet */
    sp -= 16;
    copy_out(p->pml4, sp, random_bytes, 16);
    uint64_t random_va = sp;

    uint64_t auxv[] = {
        AT_PHDR, phdr_va, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, eh->e_phnum,
        AT_PAGESZ, PAGE_SIZE, AT_ENTRY, eh->e_entry,
        AT_UID, 0, AT_EUID, 0, AT_GID, 0, AT_EGID, 0,
        AT_RANDOM, random_va, AT_EXECFN, argc ? argv_va[0] : 0,
        AT_NULL, 0,
    };
    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + sizeof auxv / 8;
    sp = (sp - words * 8) & ~15UL;      /* argc ends up 16-byte aligned */

    uint64_t w = sp;
    uint64_t v = (uint64_t)argc;
    copy_out(p->pml4, w, &v, 8); w += 8;
    for (int i = 0; i < argc; i++, w += 8)
        copy_out(p->pml4, w, &argv_va[i], 8);
    v = 0;
    copy_out(p->pml4, w, &v, 8); w += 8;
    for (int i = 0; i < envc; i++, w += 8)
        copy_out(p->pml4, w, &envp_va[i], 8);
    copy_out(p->pml4, w, &v, 8); w += 8;
    copy_out(p->pml4, w, auxv, sizeof auxv);

    *entry = eh->e_entry;
    *user_rsp = sp;
    return 0;
}
