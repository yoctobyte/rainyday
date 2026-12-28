/* Rainyday: core dumps (ticket 0213). A process that dies of a signal whose
   default action is one (SIGSEGV, SIGABRT, ...) leaves its memory and its
   threads' registers as an ELF core file, as Linux writes it: gdb, lldb and
   systemd-coredump read it.

   Where: kernel.core_pattern, a file's name (relative: in the process's
   working directory), at most RLIMIT_CORE bytes of it (0, the default:
   none), created as the process would create it, what had the name
   unlinked first (so never written through a symlink, nor into a file with
   other names); or "|program arguments": a program run by init's credentials, in the first namespaces, that reads
   the core from its standard input, whatever RLIMIT_CORE says (1: none).

   The other threads get SIGKILL and wait at the start of their exit
   (coredump_park), registers and memory still there, until it is written.
   A process that is not dumpable (set-user-id, PR_SET_DUMPABLE 0) leaves
   none (fs.suid_dumpable is 0). */
#include <stdint.h>
#include <stddef.h>
#include "coredump.h"
#include "proc.h"
#include "ptrace.h"
#include "ns.h"
#include "cred.h"
#include "fs.h"
#include "mm.h"
#include "mm/vm.h"
#include "mm/swap.h"
#include "vdso.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "errno.h"
#include "endian.h"
#include "uabi.h"
#include "lib/string.h"
#include "asm/layout.h"
#include "asm/thread.h"

#define PATTERN_MAX 128                 /* Linux's CORENAME_MAX_SIZE */
static char pattern[PATTERN_MAX] = "core";
static int core_uses_pid, core_pipe_limit;
static int piping;                      /* cores being given to programs */

#define NT_PRPSINFO 3
#define NT_AUXV     6
#define NT_SIGINFO  0x53494749
#define NT_FILE     0x46494C45
#define THREADS_WAIT (5 * HZ)           /* a thread that does not come by then is left out */

/* the segments: one a region */
struct core_seg {
    uint64_t start, end, dump;          /* dump: how much of it is in the file */
    int prot, file;                     /* file: a page not in memory is the file's, not zeros */
};

struct core {
    struct file *f;
    int pipe, failed, hole;             /* hole: the last thing was one */
    uint64_t pos, written, limit;
    uint8_t *page;                      /* one, for copies */
};

/* SIGKILL came meanwhile, to the thread writing or (sent to the process) to
   one that waits */
static int killed(void)
{
    struct proc *p = current;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].tgid == p->tgid && (&procs[i] == p || procs[i].core_parked) && (procs[i].sig_pending & SIGBIT(SIGKILL)))
            return 1;
    return 0;
}

/* ---- writing ---- */

static void out(struct core *c, const void *b, uint64_t n)
{
    const uint8_t *p = b;
    while (n && !c->failed) {
        if (!c->pipe && c->written + n > c->limit) {    /* (cut at RLIMIT_CORE) */
            n = c->limit - c->written;
            if (!n) {
                c->failed = 1;
                break;
            }
        }
        long r = file_kwrite(c->f, p, n, &c->pos);
        if (r == -EINTR && !killed()) {
            current->sig_pending = 0;   /* (SIGSTOP: it dies anyway) */
            continue;
        }
        if (r <= 0) {
            c->failed = 1;
            break;
        }
        if (c->pipe)
            c->pos += (uint64_t)r;
        p += r, n -= (uint64_t)r;
        c->written += (uint64_t)r;
        c->hole = 0;
    }
}

/* n bytes of zeros: a file's hole */
static void skip(struct core *c, uint64_t n)
{
    if (!c->pipe) {
        c->pos += n;
        c->hole |= n != 0;
        return;
    }
    memset(c->page, 0, PAGE_SIZE);
    for (uint64_t k; n && !c->failed; n -= k) {
        k = n < PAGE_SIZE ? n : PAGE_SIZE;
        out(c, c->page, k);
        if (killed())
            c->failed = 1;
    }
}

/* ---- the notes ---- */

struct notes {
    uint8_t *b;                         /* 0: only counted */
    uint64_t n;
};

/* a note: its descriptor's place (size bytes, zeros), or 0 while counting */
static uint8_t *note(struct notes *o, const char *name, uint32_t type, uint64_t size)
{
    uint32_t h[3] = { (uint32_t)strlen(name) + 1, (uint32_t)size, type };
    uint8_t *at = o->b ? o->b + o->n : 0;
    uint64_t nl = (h[0] + 3) & ~3u;
    if (at) {
        memcpy(at, h, 12);
        memcpy(at + 12, name, h[0]);
    }
    o->n += 12 + nl + ((size + 3) & ~3ULL);
    return at ? at + 12 + nl : 0;
}

static void put32_at(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }

static uint8_t *put_timeval(uint8_t *b, uint64_t ns)
{
    put_word(b, ns / 1000000000ULL);
    put_word(b + UWORD, ns / 1000 % 1000000);
    return b + 2 * UWORD;
}

/* struct elf_prstatus: a thread's ids and general registers */
static void prstatus(struct notes *o, struct proc *q, struct proc *l, int sig)
{
    long regs = arch_regset_size(NT_PRSTATUS);
    uint64_t head = 16 + 2 * UWORD + 16 + 8 * UWORD;
    uint8_t *b = note(o, "CORE", NT_PRSTATUS, (head + (uint64_t)regs + 4 + UWORD - 1) & ~(uint64_t)(UWORD - 1));
    if (!b)
        return;
    put32_at(b, (uint32_t)sig);         /* pr_info: signo, code, errno */
    put32_at(b + 4, (uint32_t)q->siginfo[sig].code);
    uint16_t cur = (uint16_t)sig;
    memcpy(b + 12, &cur, 2);
    put_word(b + 16, ubits(q->sig_pending));
    put_word(b + 16 + UWORD, ubits(q->core_blocked));
    uint8_t *p = b + 16 + 2 * UWORD;
    put32_at(p, (uint32_t)pid_vnr(q->pid));
    put32_at(p + 4, l->parent ? (uint32_t)pid_vnr(l->parent->tgid) : 0);
    put32_at(p + 8, (uint32_t)pid_vnr(l->pgid));
    put32_at(p + 12, (uint32_t)pid_vnr(l->sid));
    uint64_t ut, st;
    thread_times(q, &ut, &st);
    p = put_timeval(p + 16, ut);
    p = put_timeval(p, st);
    p = put_timeval(p, l->cutime);
    p = put_timeval(p, l->cstime);
    arch_regset_get(q, NT_PRSTATUS, p);
    put32_at(p + regs, arch_regset_size(NT_PRFPREG) > 0);
}

/* the other register sets, by the names Linux gives them */
static void regsets(struct notes *o, struct proc *q)
{
    static const uint32_t sets[] = {
        NT_PRFPREG,
        0x46E62B7F, 0x202,              /* x86: FXSAVE's, XSAVE's */
        0x100, 0x102,                   /* Power: VMX, VSX */
        0x300, 0x309, 0x30A,            /* s390: the high halves, the vector registers' low and high parts */
        0x400, 0x401,                   /* ARM: VFP, the TLS pointer */
    };
    for (unsigned i = 0; i < sizeof sets / sizeof sets[0]; i++) {
        long n = arch_regset_size(sets[i]);
        if (n <= 0)
            continue;
        uint8_t *b = note(o, i ? "LINUX" : "CORE", sets[i], (uint64_t)n);
        if (b)
            arch_regset_get(q, sets[i], b);
    }
}

/* struct elf_prpsinfo: the process. i386's and ARM's uid_t there has 16 bits */
static void prpsinfo(struct notes *o, struct proc *l)
{
    int small = UWORD == 4 && (ELF_MACHINE == 3 || ELF_MACHINE == 40), ids = small ? 2 : 4;
    uint64_t at = 2 * UWORD;
    uint8_t *b = note(o, "CORE", NT_PRPSINFO, at + 2 * (uint64_t)ids + 16 + 16 + 80);
    if (!b)
        return;
    b[1] = 'R';
    b[3] = (uint8_t)l->nice;
    uint32_t id[2] = { current->uid, current->gid };
    for (int i = 0; i < 2; i++, at += (uint64_t)ids) {
        uint16_t half = (uint16_t)(id[i] > 0xFFFF ? 65534 : id[i]);
        memcpy(b + at, small ? (void *)&half : (void *)&id[i], (size_t)ids);
    }
    put32_at(b + at, (uint32_t)pid_vnr(l->tgid));
    put32_at(b + at + 4, l->parent ? (uint32_t)pid_vnr(l->parent->tgid) : 0);
    put32_at(b + at + 8, (uint32_t)pid_vnr(l->pgid));
    put32_at(b + at + 12, (uint32_t)pid_vnr(l->sid));
    memcpy(b + at + 16, l->name, 15);
    int n = l->cmdline_len < 79 ? l->cmdline_len : 79;
    for (int i = 0; i < n; i++)         /* the arguments, spaces between */
        b[at + 32 + (uint64_t)i] = l->cmdline[i] ? (uint8_t)l->cmdline[i] : ' ';
}

/* threads there with their registers: the dying one first */
static int in_core(struct proc *q, struct proc *p)
{
    return q != p && q->tgid == p->tgid && q->core_parked && q->state != P_UNUSED && q->state != P_ZOMBIE;
}

static void all_notes(struct notes *o, struct proc *p, int sig, const uint8_t *files, uint64_t nfiles)
{
    struct proc *l = proc_leader(p);
    uint8_t *b;
    prstatus(o, p, l, sig);
    prpsinfo(o, l);
    if ((b = note(o, "CORE", NT_SIGINFO, 128)) != 0)
        siginfo_out(sig, &p->siginfo[sig], b);
    if ((b = note(o, "CORE", NT_AUXV, (uint64_t)p->mm->auxv_words * UWORD)) != 0)
        for (int i = 0; i < p->mm->auxv_words; i++)
            put_word(b + i * UWORD, p->mm->auxv[i]);
    if (nfiles && (b = note(o, "CORE", NT_FILE, nfiles)) != 0)
        memcpy(b, files, nfiles);
    regsets(o, p);
    for (int i = 0; i < proc_hi; i++)
        if (in_core(&procs[i], p)) {
            prstatus(o, &procs[i], l, sig);
            regsets(o, &procs[i]);
        }
}

/* ---- the memory ---- */

/* the first page there with something in it, in memory or swapped out, or end
   (one that is out is looked at first: a long run of them is not walked
   over again for each) */
static uint64_t next_page(struct proc *p, uint64_t va, uint64_t end)
{
    if (!swap_used || va >= end)
        return uvm_next(p, va, end);
    if (vm_get_soft(p->mm->pml4, va))
        return va;
    return vm_next_soft(p->mm->pml4, va, uvm_next(p, va, end));
}

/* does a private region of a file hold pages of its own (written: data, the
   linker's relocations)? */
static int has_own(struct proc *p, const struct vma *v)
{
    for (uint64_t va = next_page(p, v->start, v->end); va < v->end; va = next_page(p, va + PAGE_SIZE, v->end)) {
        if (swap_used && vm_get_soft(p->mm->pml4, va))
            return 1;                   /* (only such pages go out) */
        uint64_t pa = PAGE_ROUND_DOWN(uvm_lookup(p, va));
        if (pa && frame_refs(pa) - frame_pins(pa) == 1)
            return 1;
    }
    return 0;
}

/* how much of region v goes in (Linux's vma_dump_size) */
static uint64_t dump_size(struct proc *p, const struct vma *v, unsigned filter)
{
    uint64_t all = v->end - v->start;
    const char *vn = vdso_name(v);
    if (vn)
        return strcmp(vn, "[vdso]") == 0 ? all : 0;     /* (gdb unwinds through it) */
    if (v->flags & (VMA_DONTDUMP | VMA_IO))
        return 0;
    if (v->shared)
        return filter & (v->ip && v->ip->nlink ? 8 : 2) ? all : 0;
    if (!v->ip)
        return (filter & 1) && next_page(p, v->start, v->end) < v->end ? all : 0;
    if ((filter & 1) && has_own(p, v))
        return all;
    if (filter & 4)
        return all;
    uint8_t m[4];
    if ((filter & 16) && v->off == 0 && (v->prot & PROT_READ) && uvm_access(p, p->mm, v->start, m, 4, 0, 1) == 4 &&
        memcmp(m, "\177ELF", 4) == 0)
        return PAGE_SIZE;               /* (its headers: which build it is) */
    return 0;
}

/* the regions, lowest first, into *segs; and NT_FILE's descriptor (which
   file is where) into *files. The number of regions, or -1 */
static int regions(struct proc *p, struct core_seg **segs, uint8_t **files, uint64_t *nfiles)
{
    int n = 0, max = p->mm->nvmas, nf = 0;
    uint64_t names = 0, cap = 0;
    struct core_seg *s = kzalloc((size_t)(max + 1) * sizeof *s);
    char *text = 0;
    uint64_t *where = kmalloc((size_t)(max + 1) * 3 * sizeof *where);
    unsigned filter = CORE_FILTER ^ p->mm->core_filter;
    *files = 0, *nfiles = 0;
    if (!s || !where)
        goto fail;
    for (uint64_t at = 0; n < max;) {
        struct vma *v = uvm_overlap(p, at, USER_TOP);
        if (!v)
            break;
        at = v->end;
        s[n].start = v->start, s[n].end = v->end;
        s[n].prot = v->prot;
        s[n].file = v->ip != 0;
        if (v->ip && !vdso_name(v)) {
            char name[256];
            if (fs_name(0, v->ip, name, sizeof name) < 0)
                ksnprintf(name, sizeof name, "(deleted)");
            uint64_t k = strlen(name) + 1;
            if (names + k > cap) {
                char *t = kmalloc((size_t)(cap = 2 * cap + 1024));
                if (!t)
                    goto fail;
                if (text)
                    memcpy(t, text, (size_t)names);
                kfree(text);
                text = t;
            }
            memcpy(text + names, name, (size_t)k);
            names += k;
            where[3 * nf] = v->start, where[3 * nf + 1] = v->end, where[3 * nf + 2] = v->off / PAGE_SIZE;
            nf++;
        }
        s[n++].dump = dump_size(p, v, filter);  /* (may sleep: v not used after) */
    }
    if (nf) {
        uint64_t head = (2 + 3 * (uint64_t)nf) * UWORD;
        uint8_t *b = kmalloc((size_t)(head + names));
        if (!b)
            goto fail;
        put_word(b, (uint64_t)nf);
        put_word(b + UWORD, PAGE_SIZE);
        for (int i = 0; i < 3 * nf; i++)
            put_word(b + (2 + i) * UWORD, where[i]);
        memcpy(b + head, text, (size_t)names);
        *files = b, *nfiles = head + names;
    }
    kfree(text);
    kfree(where);
    *segs = s;
    return n;
fail:
    kfree(text);
    kfree(where);
    kfree(s);
    return -1;
}

static void memory(struct core *c, struct proc *p, const struct core_seg *s)
{
    uint64_t end = s->start + s->dump;
    int pages = 0;
    for (uint64_t va = s->start; va < end && !c->failed;) {
        if (!s->file) {                 /* never touched: zeros */
            uint64_t next = next_page(p, va, end);
            skip(c, next - va);
            if ((va = next) >= end)
                break;
        }
        long r = uvm_access(p, p->mm, va, c->page, PAGE_SIZE, 0, 1);
        if (r <= 0) {                   /* (past its file's end) */
            skip(c, PAGE_SIZE);
        } else {
            memset(c->page + r, 0, PAGE_SIZE - (uint64_t)r);
            out(c, c->page, PAGE_SIZE);
        }
        va += PAGE_SIZE;
        if (++pages % 64 == 0)
            yield();                    /* (a large one: the others' turn) */
        if (killed())
            c->failed = 1;
    }
}

/* ---- the file ---- */

static uint8_t *half(uint8_t *b, uint16_t v)
{
    memcpy(b, &v, 2);
    return b + 2;
}

static uint8_t *word(uint8_t *b, uint32_t v)
{
    memcpy(b, &v, 4);
    return b + 4;
}

static uint8_t *addr(uint8_t *b, uint64_t v)
{
    put_word(b, v);
    return b + UWORD;
}

#define EHDR (UWORD == 8 ? 64 : 52)
#define PHDR (UWORD == 8 ? 56 : 32)

static void ehdr(struct core *c, uint32_t flags, int phnum)
{
    uint8_t h[64], *b = h + 16;
    memset(h, 0, sizeof h);
    memcpy(h, "\177ELF", 4);
    h[4] = UWORD == 8 ? 2 : 1;
    h[5] = CPU_BIG_ENDIAN ? 2 : 1;
    h[6] = 1;
    b = half(b, 4);                     /* ET_CORE */
    b = half(b, ELF_MACHINE);
    b = word(b, 1);
    b = addr(b, 0);
    b = addr(b, EHDR);                  /* the program headers follow */
    b = addr(b, 0);
    b = word(b, flags);
    b = half(b, EHDR);
    b = half(b, PHDR);
    half(b, (uint16_t)phnum);
    out(c, h, EHDR);
}

static void phdr(struct core *c, uint32_t type, uint32_t flags, uint64_t off, uint64_t va, uint64_t filesz, uint64_t memsz,
                 uint64_t align)
{
    uint8_t h[56], *b = h;
    b = word(b, type);
    if (UWORD == 8)
        b = word(b, flags);
    b = addr(b, off);
    b = addr(b, va);
    b = addr(b, 0);
    b = addr(b, filesz);
    b = addr(b, memsz);
    if (UWORD == 4)
        b = word(b, flags);
    addr(b, align);
    out(c, h, PHDR);
}

static int elf_core(struct core *c, struct proc *p, int sig)
{
    struct core_seg *s = 0;
    uint8_t *files = 0;
    uint64_t nfiles = 0;
    struct notes o = { 0, 0 };
    int n = regions(p, &s, &files, &nfiles), done = 0;
    if (n < 0 || n + 1 >= 0xFFFF)       /* (e_phnum has 16 bits) */
        goto out;
    all_notes(&o, p, sig, files, nfiles);
    uint64_t len = o.n;
    o = (struct notes){ kzalloc((size_t)len), 0 };
    if (!o.b)
        goto out;
    all_notes(&o, p, sig, files, nfiles);
    uint32_t flags = 0;                 /* (the ABI, where e_flags says it: the program's own) */
    if (p->mm->exe && fs_read(p->mm->exe, UWORD == 8 ? 48 : 36, &flags, 4) != 4)
        flags = 0;
    ehdr(c, flags, n + 1);
    uint64_t at = EHDR + (uint64_t)(n + 1) * PHDR;
    phdr(c, 4, 0, at, 0, len, 0, 0);    /* PT_NOTE */
    uint64_t data = PAGE_ROUND_UP(at + len);
    for (int i = 0; i < n; i++) {
        uint32_t fl = (s[i].prot & PROT_READ ? 4u : 0) | (s[i].prot & PROT_WRITE ? 2u : 0) | (s[i].prot & PROT_EXEC ? 1u : 0);
        phdr(c, 1, fl, data, s[i].start, s[i].dump, s[i].end - s[i].start, PAGE_SIZE);
        data += s[i].dump;
    }
    out(c, o.b, len);
    skip(c, PAGE_ROUND_UP(at + len) - (at + len));
    for (int i = 0; i < n && !c->failed; i++)
        memory(c, p, &s[i]);
    if (c->hole && !c->failed && !c->pipe) {    /* its length, a hole at the end too */
        uint8_t zero = 0;
        c->pos--;
        out(c, &zero, 1);
    }
    done = 1;
out:
    kfree(o.b);
    kfree(files);
    kfree(s);
    return done;
}

/* ---- its name ---- */

struct text {
    char *b;
    size_t n, max;
};

static void add(struct text *t, const char *s, char slash)
{
    for (; *s && t->n + 1 < t->max; s++)
        t->b[t->n++] = *s == '/' ? slash : *s;
    t->b[t->n] = 0;
}

/* a name a program chose (its own, the host's): no path of its own, neither
   by a slash nor as "." or ".." nor by being empty */
static void add_name(struct text *t, const char *s)
{
    size_t from = t->n;
    add(t, s, '!');
    if (t->n == from)
        add(t, "!", '!');
    else if (!strcmp(t->b + from, ".") || !strcmp(t->b + from, ".."))
        t->b[from] = '!';
}

static void add_num(struct text *t, uint64_t v)
{
    char d[24];
    ksnprintf(d, sizeof d, "%llu", (unsigned long long)v);
    add(t, d, '/');
}

/* core_pattern's %x; %p seen: 1 */
static int expand(struct text *t, const char **fp, struct proc *p, int sig)
{
    struct proc *l = proc_leader(p);
    const char *base = l->exe;
    int64_t sec, ns;
    char x = *++*fp;
    if (!x)
        return 0;
    ++*fp;
    switch (x) {
    case '%': add(t, "%", '/'); break;
    case 'p': add_num(t, (uint64_t)pid_vnr(l->tgid)); return 1;
    case 'P': add_num(t, (uint64_t)l->tgid); break;
    case 'i': add_num(t, (uint64_t)pid_vnr(p->pid)); break;
    case 'I': add_num(t, (uint64_t)p->pid); break;
    case 'u': add_num(t, p->uid); break;
    case 'g': add_num(t, p->gid); break;
    case 'd': add_num(t, 1); break;     /* (the mode it is dumped in: only dumpable ones are) */
    case 's': add_num(t, (uint64_t)sig); break;
    case 't': realtime_now(&sec, &ns); add_num(t, (uint64_t)sec); break;
    case 'h': add_name(t, ns_of(p, NS_UTS)->uts.host); break;
    case 'e': add_name(t, l->name); break;
    case 'f':
        for (const char *s = l->exe; *s; s++)
            if (*s == '/')
                base = s + 1;
        add_name(t, base);
        break;
    case 'E': add_name(t, l->exe); break;
    case 'c': add_num(t, p->rlim[4].cur); break;
    case 'F': add_num(t, 3); break;     /* (the program's descriptor for the process: to_program) */
    case 'C': add_num(t, (uint64_t)cpu_index()); break;
    default: break;                     /* (unknown: nothing, as Linux) */
    }
    return 0;
}

long sysctl_core(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    if (write && !capable(CAP_SYS_ADMIN))
        return -EPERM;                  /* (core_pattern names a program run as root) */
    if (ip->arg)
        return sysctl_int(ip->arg == 1 ? &core_uses_pid : &core_pipe_limit, off, buf, n, write);
    if (!write) {
        char t[PATTERN_MAX + 1];
        uint64_t len = strlen(pattern);
        memcpy(t, pattern, len);
        t[len++] = '\n';
        if (off >= len)
            return 0;
        n = n < len - off ? n : len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    const char *s = buf;
    uint64_t k = 0;
    while (k < n && s[k] && s[k] != '\n')
        k++;
    if (off || k >= PATTERN_MAX)
        return -EINVAL;
    memcpy(pattern, s, k);
    pattern[k] = 0;
    return (long)n;
}

/* ---- the whole ---- */

void coredump_park(struct proc *p)
{
    struct proc *l = proc_leader(p);
    if (!l->core_by || l->core_by == p || !p->mm)
        return;
    arch_thread_sync(p);
    p->core_blocked = p->sig_blocked;
    p->core_parked = 1;
    wakeup(&l->core_by);
    p->sig_pending = 0;                 /* (a SIGKILL from here on is meant for the writing: killed()) */
    while (l->core_by)
        sleep_nointr(&p->core_parked);
    p->core_parked = 0;
}

/* the other threads stopped, their registers saved */
static void stop_others(struct proc *p, struct proc *l)
{
    for (int i = 0; i < proc_hi; i++)
        if (&procs[i] != p && procs[i].tgid == p->tgid && procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE)
            signal_send(&procs[i], SIGKILL);
    for (uint64_t until = ticks + THREADS_WAIT; ticks < until;) {
        int left = 0;
        for (int i = 0; i < proc_hi; i++) {
            struct proc *q = &procs[i];
            left += q != p && q->tgid == p->tgid && q->state != P_UNUSED && q->state != P_ZOMBIE && !q->core_parked;
        }
        if (!left)
            return;
        sleep_nointr_until(&l->core_by, ticks + HZ / 20);
    }
}

static int core_signal(int sig)
{
    return sig == SIGQUIT || sig == SIGILL || sig == SIGTRAP || sig == SIGABRT || sig == SIGBUS || sig == SIGFPE ||
           sig == SIGSEGV || sig == SIGXCPU || sig == SIGXFSZ || sig == SIGSYS;
}

/* core_pattern's program started, its standard input the core: c->f is
   the pipe's other end */
static int to_program(struct core *c, struct proc *p, int sig)
{
    struct { char *argv[34]; char text[1024]; } *a = kzalloc(sizeof *a);
    if (!a)
        return 0;
    struct text t = { a->text, 0, sizeof a->text - 1 };
    int n = 0, pidfd = 0;
    for (const char *f = pattern + 1; *f && n < HELPER_ARGS;) {
        while (*f == ' ')
            f++;
        if (!*f)
            break;
        a->argv[n++] = t.b + t.n;       /* (split before the %s are filled in: a name with a space stays one) */
        while (*f && *f != ' ') {
            char one[2] = { *f, 0 };
            if (*f == '%')
                pidfd |= f[1] == 'F', expand(&t, &f, p, sig);
            else
                add(&t, one, '/'), f++;
        }
        if (t.n + 1 < t.max)
            t.n++;
    }
    struct file *in = 0;
    int r = n ? pipe_create(&in, &c->f) : -ENOENT;
    if (r == 0 && (r = user_helper(a->argv, in, pidfd ? p->tgid : 0)) < 0) {     /* (in: the program's now, or closed) */
        file_close(c->f);
        c->f = 0;
    }
    kfree(a);
    return r == 0;
}

static int to_file(struct core *c, struct proc *p, int sig)
{
    char name[PATTERN_MAX * 2];
    struct text t = { name, 0, sizeof name };
    int pid = 0;
    name[0] = 0;
    for (const char *f = pattern; *f;) {
        char one[2] = { *f, 0 };
        if (*f == '%')
            pid |= expand(&t, &f, p, sig);
        else
            add(&t, one, '/'), f++;
    }
    if (core_uses_pid && !pid) {
        add(&t, ".", '/');
        add_num(&t, (uint64_t)pid_vnr(p->tgid));
    }
    c->limit = p->rlim[4].cur;
    if (c->limit < PAGE_SIZE || !name[0])
        return 0;
    c->f = file_create_core(name);
    return c->f != 0;
}

/* (any thread may have said no) */
static int dumpable(struct proc *p)
{
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].tgid == p->tgid && (procs[i].dumpable != 1 || procs[i].exec_gains))
            return 0;
    return 1;
}

int coredump(int sig)
{
    struct proc *p = current, *l = proc_leader(p);
    int pipe = pattern[0] == '|', wrote = 0, counted = 0;
    if (!core_signal(sig) || !p->mm || p->tgid == 1 || !dumpable(p) || l->group_exit || !pattern[0] ||
        (pipe ? p->rlim[4].cur == 1 : p->rlim[4].cur < PAGE_SIZE))
        return 0;
    if (pipe && core_pipe_limit && piping >= core_pipe_limit) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d (%s): %d cores being taken already: none of it\n", p->tgid, p->name, piping);
        return 0;
    }
    struct core c = { .pipe = pipe, .page = kmalloc(PAGE_SIZE) };
    if (!c.page)
        return 0;
    l->group_exit = 1;
    l->group_status = sig;
    l->core_by = p;
    p->core_blocked = p->sig_blocked;
    p->sig_blocked = ~0ULL;             /* (SIGKILL alone ends the writing) */
    arch_thread_sync(p);
    stop_others(p, l);
    if (pipe)
        piping++, counted = 1;
    if (pipe ? to_program(&c, p, sig) : to_file(&c, p, sig)) {
        wrote = elf_core(&c, p, sig);
        struct pipe *pp = pipe ? c.f->pipe : 0;
        if (pp && core_pipe_limit) {    /* it may look at /proc/PID until it is done: waited for */
            pipe_finish(pp, killed);
        }
        file_close(c.f);
    }
    if (counted)
        piping--;
    if (wrote)
        l->group_status = sig | 0x80;
    l->core_by = 0;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].tgid == p->tgid && procs[i].core_parked)
            wakeup(&procs[i].core_parked);
    kfree(c.page);
    return wrote;
}
