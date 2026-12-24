/* Rainyday: the vDSO (ticket 0096; vdso.h). Built once at boot, in a file of
   its own (an anonymous one, as memfd's) of three pages:
     0  the vvar page: the clock's base, kept current by the kernel
     1  the vDSO: an ELF shared object (the header, the dynamic section,
        the symbols and their versions), then the arch's code (vdso.S)
     2  a vvar page whose mode is 0: always the system call (a process in a
        time namespace other than the first, as its offsets are not here)
   exec maps page 0 or 2 read-only as [vvar] and page 1 below it as
   [vdso], both private: they are the file's pages until a debugger
   writes one, which gets a copy. The code finds the vvar page as the page
   before its own. The symbols are Linux's (asm/vdso.h: on x86-64
   __vdso_clock_gettime and the others, version LINUX_2.6) so that musl and glibc use them unchanged. */
#include <stdint.h>
#include "vdso.h"
#include "endian.h"
#include "asm/clock.h"
#include "asm/barrier.h"
#include "asm/layout.h"
#include "asm/vdso.h"
#include "fs.h"
#include "mm.h"
#include "ns.h"
#include "proc.h"
#include "kprintf.h"
#include "lib/string.h"

#ifndef VDSO_MODE
#define VDSO_MODE 1
#endif

extern const char vdso_code_start[], vdso_code_end[];
void realtime_base(uint64_t *sec, uint64_t *ns);       /* syscall.c */

#define VVAR_OFF     0
#define VDSO_OFF     PAGE_SIZE           /* (as mapped: the code after its data, each of its page's colour, mm.h) */
#define VVAR_NS_OFF  (2 * PAGE_SIZE)

static struct inode *vdso_ip;           /* the file (held for good); 0: no vDSO */
static struct vvar *vv;                 /* its page 0, as the kernel writes it */

/* ---- the ELF image ------------------------------------------------------ */

#ifdef USER_ILP32                       /* a word of the program's ELF (ELFCLASS32 or 64) */
typedef uint32_t eword;
#else
typedef uint64_t eword;
#endif
#ifdef ARCH_HASH64                       /* a word of its hash table */
typedef uint64_t hword;
#else
typedef uint32_t hword;
#endif
struct ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    eword entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
#ifdef USER_ILP32
struct phdr {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct sym {
    uint32_t name, value, size;
    uint8_t info, other;
    uint16_t shndx;
};
#else
struct phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
struct sym {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
};
#endif
struct verdef {
    uint16_t version, flags, ndx, cnt;
    uint32_t hash, aux, next;
};
struct verdaux {
    uint32_t name, next;
};

static const struct { const char *name, *code; int weak; } syms[] = { { "", 0, 0 }, VDSO_SYMS };
#define NSYM ((int)(sizeof syms / sizeof syms[0]))      /* the empty one, then the arch's */
static uint64_t code_off;               /* the code, in the page */

static uint32_t elf_hash(const char *s)
{
    uint32_t h = 0;
    for (; *s; s++) {
        h = (h << 4) + (uint8_t)*s;
        uint32_t g = h & 0xF0000000u;
        if (g)
            h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

/* the image into page (zeroed): 0 if the code does not fit */
static int build(uint8_t *page)
{
    uint64_t code_len = (uint64_t)(vdso_code_end - vdso_code_start);
    /* the layout: header, two program headers, the dynamic section, the
       hash table, symbols, versions of each, version definitions, names,
       the code (16-aligned) */
    uint64_t at = sizeof(struct ehdr);
    uint64_t ph_at = at;            at += 2 * sizeof(struct phdr);
    uint64_t dyn_at = at;           at += 10 * 2 * sizeof(eword);
    uint64_t hash_at = at;          at += (2 + 1 + (uint64_t)NSYM) * sizeof(hword);
    at = (at + 7) & ~7UL;
    uint64_t sym_at = at;           at += (uint64_t)NSYM * sizeof(struct sym);
    uint64_t versym_at = at;        at += (uint64_t)NSYM * 2;
    at = (at + 3) & ~3UL;
    uint64_t verdef_at = at;        at += 2 * (sizeof(struct verdef) + sizeof(struct verdaux));
    uint64_t str_at = at;
    char *str = (char *)page + str_at;
    uint64_t sl = 1;                    /* (str[0]: the empty name) */
    uint32_t name_off[sizeof syms / sizeof syms[0]];
    name_off[0] = 0;
    for (int i = 1; i < NSYM; i++) {
        size_t k = strlen(syms[i].name) + 1;
        memcpy(str + sl, syms[i].name, k);
        name_off[i] = (uint32_t)sl;
        sl += k;
    }
    uint32_t soname = (uint32_t)sl;
    memcpy(str + sl, "linux-vdso.so.1", 16);
    sl += 16;
    uint32_t ver = (uint32_t)sl;
    memcpy(str + sl, VDSO_VERSION, sizeof VDSO_VERSION);
    sl += sizeof VDSO_VERSION;
    at += sl;
    uint64_t code_at = (at + 15) & ~15UL;
    if (code_at + code_len > PAGE_SIZE)
        return 0;
    memcpy(page + code_at, vdso_code_start, code_len);
    code_off = code_at;

    struct ehdr *e = (struct ehdr *)page;
    memcpy(e->ident, "\177ELF\2\1\1", 7);   /* 64-bit, little-endian, version 1 */
    e->ident[4] = sizeof(eword) / 4;    /* (or 32-bit) */
    e->ident[5] = CPU_BIG_ENDIAN ? 2 : 1;
    e->type = 3;                        /* ET_DYN */
    e->machine = ELF_MACHINE;
    e->version = 1;
    e->phoff = ph_at;
    e->ehsize = sizeof *e;
    e->phentsize = sizeof(struct phdr);
    e->phnum = 2;
    e->shentsize = sizeof(eword) == 8 ? 64 : 40;
    struct phdr *ph = (struct phdr *)(page + ph_at);
    ph[0] = (struct phdr){ .type = 1, .flags = 5, .filesz = PAGE_SIZE, .memsz = PAGE_SIZE, .align = PAGE_SIZE };     /* PT_LOAD, r-x */
    ph[1] = (struct phdr){ .type = 2, .flags = 4, .offset = (eword)dyn_at, .vaddr = (eword)dyn_at, .paddr = (eword)dyn_at,
                          .filesz = 20 * sizeof(eword), .memsz = 20 * sizeof(eword), .align = sizeof(eword) };  /* PT_DYNAMIC */

    eword *dyn = (eword *)(page + dyn_at);
    const eword d[] = {
        4, hash_at,                     /* DT_HASH */
        5, str_at,                      /* DT_STRTAB */
        6, sym_at,                      /* DT_SYMTAB */
        10, sl,                         /* DT_STRSZ */
        11, sizeof(struct sym),         /* DT_SYMENT */
        14, soname,                     /* DT_SONAME */
        0x6ffffff0, versym_at,          /* DT_VERSYM */
        0x6ffffffc, verdef_at,          /* DT_VERDEF */
        0x6ffffffd, 2,                  /* DT_VERDEFNUM */
        0, 0,
    };
    memcpy(dyn, d, sizeof d);

    /* one bucket: every symbol on its chain */
    hword *h = (hword *)(page + hash_at);
    h[0] = 1;
    h[1] = (uint32_t)NSYM;
    h[2] = (uint32_t)NSYM - 1;
    for (int i = 0; i < NSYM; i++)
        h[3 + i] = i > 0 ? (uint32_t)(i - 1) : 0;

    struct sym *s = (struct sym *)(page + sym_at);
    uint16_t *vs = (uint16_t *)(page + versym_at);
    for (int i = 1; i < NSYM; i++) {
        s[i].name = name_off[i];
        s[i].info = syms[i].weak ? 0x22 : 0x12;     /* a function, weak or global */
        s[i].shndx = 1;                     /* (defined: any section but none) */
        s[i].value = code_at + (uint64_t)(syms[i].code - vdso_code_start);
        vs[i] = 2;                          /* the version */
    }

    struct verdef *vd = (struct verdef *)(page + verdef_at);
    struct verdaux *va = (struct verdaux *)(vd + 1);
    *vd = (struct verdef){ 1, 1, 1, 1, elf_hash("linux-vdso.so.1"), sizeof *vd,
                           sizeof *vd + sizeof *va };      /* the base: VER_FLG_BASE */
    va->name = soname;
    vd = (struct verdef *)(va + 1);
    va = (struct verdaux *)(vd + 1);
    *vd = (struct verdef){ 1, 0, 2, 1, elf_hash(VDSO_VERSION), sizeof *vd, 0 };
    va->name = ver;
    return 1;
}

/* ---- the vvar page ------------------------------------------------------ */

void vdso_update(void)
{
    if (!vv)
        return;
    uint64_t base, hz, sec, ns;
    int fine = clock_base(&base, &hz);
    realtime_base(&sec, &ns);
    vv->seq++;
    dma_wmb();                          /* (in this order for the other CPUs too) */
    vv->tsc_base = base;
    vv->tsc_hz = fine ? hz : 0;
    vv->epoch_sec = sec;
    vv->epoch_ns = ns;
    vv->ticks = ticks;
    vv->tick_ns = 1000000000 / HZ;
    vv->mode = vdso_slow ? 0 : VDSO_MODE;              /* (vdso.fast=0: mapped, but every read the system call) */
    dma_wmb();
    vv->seq++;
}

void vdso_tick(uint64_t t)
{
    if (vv)
        *(volatile uint64_t *)&vv->ticks = t;   /* (one aligned store: read whole) */
}

void vdso_init(void)
{
    struct inode *ip = fs_anon_file(0444, "vdso");
    uint8_t *img = kpages_alloc(1);
    if (!ip || !img) {
        kprintf("rainyday: no vDSO (no memory)\n");
        return;
    }
    memset(img, 0, PAGE_SIZE);
    uint64_t pa = 0;
    if (!build(img) || fs_truncate(ip, 3 * PAGE_SIZE) < 0 || fs_write(ip, VDSO_OFF, img, PAGE_SIZE) != (long)PAGE_SIZE ||
        fs_page(ip, VVAR_OFF / PAGE_SIZE, &pa, 1) < 0 || !pa) {
        kprintf("rainyday: no vDSO (its image)\n");
        kpages_free(img, 1);
        return;
    }
    kpages_free(img, 1);
    uint64_t pa1 = 0;
    if (fs_page(ip, VVAR_NS_OFF / PAGE_SIZE, &pa1, 1) < 0 || !pa1)
        return;                         /* (page 2 stays zero: mode 0) */
    vv = P2V(pa);
    vdso_ip = ip;
    vdso_update();
}

/* ---- mapping it --------------------------------------------------------- */

/* the vvar page that fits p's time namespace */
static uint64_t vvar_off(struct proc *p)
{
    return timens_initial(p) ? VVAR_OFF : VVAR_NS_OFF;
}

static struct vma *region(struct proc *p, uint64_t lo, uint64_t hi, int prot, uint64_t off, int flags)
{
    if (uvm_add(p, lo, hi, prot) < 0)
        return 0;
    struct vma *v = uvm_find(p, lo);
    v->ip = vdso_ip;
    v->off = off;
    v->flags |= flags;
    inode_hold(vdso_ip);
    return v;
}

uint64_t vdso_map(struct proc *p)
{
    if (!vdso_ip || vdso_off)
        return 0;
    long at = uvm_place_like(p, 0, 2 * PAGE_SIZE, VVAR_OFF);
    if (at < 0)
        return 0;
    uint64_t a = (uint64_t)at;
    if (!region(p, a, a + PAGE_SIZE, PROT_READ, vvar_off(p), VMA_NOWRITE | VMA_NOEXEC | VMA_DONTDUMP))
        return 0;
    if (!region(p, a + PAGE_SIZE, a + 2 * PAGE_SIZE, PROT_READ | PROT_EXEC, VDSO_OFF, 0))
        return 0;
    return a + PAGE_SIZE;
}

/* p entered another time namespace (fork, setns): its [vvar] regions read
   the page that fits, from the next touch. Back to the fast one only when
   no other process shares the memory (CLONE_VM): the slow one is right in
   every namespace. */
void vdso_timens(struct proc *p)
{
    if (!vdso_ip || !p->mm)
        return;
    uint64_t want = vvar_off(p);
    if (want == VVAR_OFF && p->mm->refs > 1)
        return;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->ip == vdso_ip && v->off != VDSO_OFF && v->off != want && v->end - v->start == PAGE_SIZE) {
            v->off = want;
            uvm_discard(p, v->start, v->end);
        }
}

uint64_t vdso_code_at(struct proc *p, const char *fn)
{
    for (struct vma *v = vdso_ip && p->mm ? p->mm->vmas : 0; v; v = v->next)
        if (v->ip == vdso_ip && v->off == VDSO_OFF)
            return v->start + code_off + (uint64_t)(fn - vdso_code_start);
    return 0;
}

const char *vdso_name(const struct vma *v)
{
    if (!vdso_ip || v->ip != vdso_ip)
        return 0;
    return v->off >= VDSO_OFF ? "[vdso]" : "[vvar]";
}
