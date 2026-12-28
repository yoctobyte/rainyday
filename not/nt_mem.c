/* NOT: virtual memory (ticket 0084). NT reserves and commits; here a
   reservation is a mapping without access (mmap PROT_NONE, NORESERVE),
   committing is mprotect over it, decommitting maps it anew without
   access (the contents go), releasing unmaps it; all delegated, so they
   happen in the client. Reservations land on 64 KiB, as NT's do (a
   larger mapping, its ends cut off). What a range is now: the client's
   /proc/PID/maps, and NOT's own record of reservations. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "not.h"

#define MEM_COMMIT   0x1000
#define MEM_RESERVE  0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE  0x8000
#define MEM_FREE     0x10000
#define MEM_PRIVATE  0x20000
#define MEM_MAPPED   0x40000
#define MEM_IMAGE    0x1000000
#define GRAN         0x10000ull

/* the reservations NOT made (per process) */
#define NRES 4096
static struct res { int pid; uint64_t base, size; uint32_t prot; } res[NRES];

static void res_add(int pid, uint64_t base, uint64_t size, uint32_t prot)
{
    for (int i = 0; i < NRES; i++)
        if (!res[i].pid) {
            res[i] = (struct res){ pid, base, size, prot };
            return;
        }
}

static struct res *res_find(int pid, uint64_t addr)
{
    for (int i = 0; i < NRES; i++)
        if (res[i].pid == pid && addr >= res[i].base && addr < res[i].base + res[i].size)
            return &res[i];
    return 0;
}

static int linux_prot(uint32_t p)
{
    switch (p & 0xFF) {
    case 0x01: return PROT_NONE;                                /* PAGE_NOACCESS */
    case 0x02: return PROT_READ;                                /* PAGE_READONLY */
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;        /* READWRITE, WRITECOPY */
    case 0x10: return PROT_EXEC;                                /* PAGE_EXECUTE */
    case 0x20: return PROT_READ | PROT_EXEC;                    /* EXECUTE_READ */
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
    }
    return -1;
}

static uint32_t nt_prot(const char *perms)                      /* "rwxp" */
{
    int r = perms[0] == 'r', w = perms[1] == 'w', x = perms[2] == 'x';
    if (x)
        return w ? 0x40 : r ? 0x20 : 0x10;
    return w ? 0x04 : r ? 0x02 : 0x01;
}

/* the mapping of pid holding addr (else: the gap it is in, *mapped 0) */
static int region(int pid, uint64_t addr, uint64_t *lo, uint64_t *hi, char perms[5], int *mapped, int *file)
{
    char path[64], line[512];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *f = fopen(path, "r");
    int t;
    if (f && fgetc(f) == EOF && (t = thread_live_tid(pid))) {  /* (its first thread gone: its maps by another) */
        fclose(f);
        snprintf(path, sizeof path, "/proc/%d/maps", t);
        f = fopen(path, "r");
    } else if (f)
        rewind(f);
    if (!f)
        return -1;
    uint64_t prev_end = 0x10000;
    long seen = 0;
    *mapped = 0;
    *lo = prev_end;
    *hi = 0x7FFFFFFF0000ull;
    while (fgets(line, sizeof line, f)) {
        seen += (long)strlen(line);
        unsigned long long a, b, off, ino;
        char p[5] = { 0 };
        unsigned dmaj, dmin;
        if (sscanf(line, "%llx-%llx %4s %llx %x:%x %llu", &a, &b, p, &off, &dmaj, &dmin, &ino) < 7)
            continue;
        if (addr < a) {
            *lo = prev_end > addr ? addr & ~0xFFFull : prev_end;
            *hi = a;
            break;
        }
        if (addr < b) {
            *lo = a;
            *hi = b;
            memcpy(perms, p, 5);
            *mapped = 1;
            *file = ino != 0;
            break;
        }
        prev_end = b;
        *lo = b;
    }
    if (!*mapped && seen >= 32000) {   /* (0150: the kernel's maps cut at 32 KiB: the address past it, not unmapped) */
        static int said;
        if (!said++)
            fprintf(stderr, "not: %d: /proc/%d/maps ends at %ld bytes, before %#llx\n", pid, pid, seen,
                    (unsigned long long)addr);
    }
    fclose(f);
    return 0;
}

/* ---- NtAllocateVirtualMemory(process, *base, zerobits, *size, type, protect) ---- */

static void alloc_finish(struct call *c, uint64_t base, uint64_t size)
{
    if (poke(c->q.pid, arg(c, 1), &base, 8) || poke(c->q.pid, arg(c, 3), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* v: 0 base asked, 1 size, 2 type, 3 protect, 4 the big mapping, 5 its size, 6 aligned base */
static void alloc_tail_cut(struct call *c, int64_t r)
{
    (void)r;
    res_add(c->q.pid, c->v[6], c->v[1], (uint32_t)c->v[3]);
    alloc_finish(c, c->v[6], c->v[1]);
}

static void alloc_head_cut(struct call *c, int64_t r)
{
    (void)r;
    uint64_t end = c->v[6] + c->v[1], big_end = c->v[4] + c->v[5];
    if (big_end > end)
        delegate(c, alloc_tail_cut, L_munmap, end, big_end - end, 0, 0, 0, 0);
    else
        alloc_tail_cut(c, 0);
}

static void alloc_mapped_anywhere(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    c->v[4] = (uint64_t)r;
    c->v[6] = ((uint64_t)r + GRAN - 1) & ~(GRAN - 1);
    if (traced("vm"))
        fprintf(stderr, "not: %d/%d vm   at %#llx\n", c->q.pid, c->q.tid, (unsigned long long)c->v[6]);
    if (c->v[6] > c->v[4])
        delegate(c, alloc_head_cut, L_munmap, c->v[4], c->v[6] - c->v[4], 0, 0, 0, 0);
    else
        alloc_head_cut(c, 0);
}

static void alloc_mapped_at(struct call *c, int64_t r)
{
    if (r < 0 && r > -4096) {
        done(c, STATUS_CONFLICTING_ADDRESSES);
        return;
    }
    if (c->v[2] & MEM_RESERVE)
        res_add(c->q.pid, c->v[0], c->v[1], (uint32_t)c->v[3]);
    alloc_finish(c, c->v[0], c->v[1]);
}

static void alloc_committed(struct call *c, int64_t r)
{
    if (r == -12) {                     /* (ENOMEM: not mapped there: a new mapping, if the place is free) */
        delegate(c, alloc_mapped_at, L_mmap, c->v[0], c->v[1], (uint64_t)linux_prot((uint32_t)c->v[3]),
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, (uint64_t)-1, 0);
        return;
    }
    if (r < 0) {
        done(c, from_errno(r));
        return;
    }
    alloc_finish(c, c->v[0], c->v[1]);
}

/* ---- another running process's memory (VirtualAllocEx, VirtualFreeEx, VirtualProtectEx): the Linux calls
   run by one of its threads (remote_run), the answer the requester's. Requester's v as above, 7 the process,
   8 the step, 9 what: 0 anywhere, 1 a reservation at base, 2 a commit ---- */

static void remote_fin(struct call *held, struct call *c, uint32_t st, uint64_t base, uint64_t size)
{
    remote_end(held);
    if (st)
        done(c, st);
    else
        alloc_finish(c, base, size);
}

static void ralloc_k(struct call *held, int64_t r)
{
    struct call *c = remote_req(held);
    int pid = (int)c->v[7];
    switch (c->v[8]) {
    case 0:                             /* anywhere: the big mapping, then its head and tail cut */
        if (r < 0 && r > -4096) {
            remote_fin(held, c, STATUS_NO_MEMORY, 0, 0);
            return;
        }
        c->v[4] = (uint64_t)r;
        c->v[6] = ((uint64_t)r + GRAN - 1) & ~(GRAN - 1);
        c->v[8] = 1;
        if (c->v[6] > c->v[4]) {
            delegate(held, ralloc_k, L_munmap, c->v[4], c->v[6] - c->v[4], 0, 0, 0, 0);
            return;
        }
        /* fall through */
    case 1: {
        uint64_t end = c->v[6] + c->v[1], big_end = c->v[4] + c->v[5];
        c->v[8] = 2;
        if (big_end > end) {
            delegate(held, ralloc_k, L_munmap, end, big_end - end, 0, 0, 0, 0);
            return;
        }
    }
        /* fall through */
    case 2:
        res_add(pid, c->v[6], c->v[1], (uint32_t)c->v[3]);
        remote_fin(held, c, 0, c->v[6], c->v[1]);
        return;
    case 3:                             /* a mapping at base */
        if (r < 0 && r > -4096) {
            remote_fin(held, c, STATUS_CONFLICTING_ADDRESSES, 0, 0);
            return;
        }
        if (c->v[2] & MEM_RESERVE)
            res_add(pid, c->v[0], c->v[1], (uint32_t)c->v[3]);
        remote_fin(held, c, 0, c->v[0], c->v[1]);
        return;
    case 4:                             /* a commit: not mapped there yet, a new mapping */
        if (r == -12) {
            c->v[8] = 3;
            delegate(held, ralloc_k, L_mmap, c->v[0], c->v[1], (uint64_t)linux_prot((uint32_t)c->v[3]),
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, (uint64_t)-1, 0);
            return;
        }
        remote_fin(held, c, r < 0 ? from_errno(r) : 0, c->v[0], c->v[1]);
        return;
    }
}

static void ralloc_go(struct call *c, struct call *held)
{
    int prot = c->v[2] & MEM_COMMIT ? linux_prot((uint32_t)c->v[3]) : PROT_NONE;
    if (c->v[9] == 0) {
        c->v[8] = 0;
        delegate(held, ralloc_k, L_mmap, 0, c->v[5], (uint64_t)prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                 (uint64_t)-1, 0);
    } else if (c->v[9] == 1) {
        c->v[8] = 3;
        delegate(held, ralloc_k, L_mmap, c->v[0], c->v[1], (uint64_t)prot,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, (uint64_t)-1, 0);
    } else {
        c->v[8] = 4;
        delegate(held, ralloc_k, L_mprotect, c->v[0], c->v[1], (uint64_t)prot, 0, 0, 0);
    }
}

/* VirtualFreeEx: v 0 base, 1 size, 2 type, 7 the process */
static void rfree_k(struct call *held, int64_t r)
{
    struct call *c = remote_req(held);
    if (r >= 0 && (c->v[2] & MEM_RELEASE)) {
        struct res *x = res_find((int)c->v[7], c->v[0]);
        if (x && x->base == c->v[0])
            x->pid = 0;
    }
    remote_fin(held, c, r < 0 ? from_errno(r) : 0, c->v[0], c->v[1]);
}

static void rfree_go(struct call *c, struct call *held)
{
    if (c->v[2] & MEM_RELEASE)
        delegate(held, rfree_k, L_munmap, c->v[0], c->v[1], 0, 0, 0, 0);
    else
        delegate(held, rfree_k, L_mmap, c->v[0], c->v[1], PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, (uint64_t)-1, 0);
}

/* VirtualProtectEx: v 0 base, 1 size, 2 the old protection, 3 the Linux one */
static void rprot_k(struct call *held, int64_t r)
{
    struct call *c = remote_req(held);
    if (r < 0) {
        remote_fin(held, c, r == -12 ? STATUS_MEMORY_NOT_ALLOCATED : from_errno(r), 0, 0);
        return;
    }
    uint32_t old = (uint32_t)c->v[2];
    if (poke(c->q.pid, arg(c, 4), &old, 4)) {
        remote_fin(held, c, STATUS_ACCESS_VIOLATION, 0, 0);
        return;
    }
    remote_fin(held, c, 0, c->v[0], c->v[1]);
}

static void rprot_go(struct call *c, struct call *held)
{
    delegate(held, rprot_k, L_mprotect, c->v[0], c->v[1], c->v[3], 0, 0, 0);
}

/* the running process a handle names, other than the caller (0: the caller's own; -1: not a process) */
static int other_process(struct call *c)
{
    if (arg(c, 0) == (uint64_t)-1)
        return 0;
    int pid = proc_handle_pid(c->q.pid, arg(c, 0));
    return !pid ? -1 : pid == c->q.pid ? 0 : pid;
}

/* (NOT_TRACE=vmstack: the call's first 8 return addresses in modules on its stack, with WHAT, BASE and SIZE: 0153) */
static void vm_stack_log(struct call *c, const char *what, uint64_t base, uint64_t size)
{
    uint64_t st[128];
    char line[1024], m[160];
    size_t o = (size_t)snprintf(line, sizeof line, "not: %d/%d %s %#llx+%#llx:", c->q.pid, c->q.tid, what,
                                (unsigned long long)base, (unsigned long long)size);
    int k = 0;
    if (!peek(c->q.pid, c->q.rsp, st, sizeof st))
        for (int i = 0; i < 128 && k < 8 && o < sizeof line - 1; i++) {
            nt_where(c, st[i], m, sizeof m);
            if (m[0]) {
                o += (size_t)snprintf(line + o, sizeof line - o, " %s", m);
                k++;
            }
        }
    fprintf(stderr, "%s\n", line);
}

void nt_allocate_virtual_memory(struct call *c)
{
    if (arg(c, 0) != (uint64_t)-1 && proc_mem(c, 0))      /* (a process made, not started yet) */
        return;
    int other = other_process(c);
    if (other < 0) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint64_t base = 0, size = 0;
    if (peek(c->q.pid, arg(c, 1), &base, 8) || peek(c->q.pid, arg(c, 3), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint32_t type = (uint32_t)arg(c, 4), protect = (uint32_t)arg(c, 5);
    int lp = linux_prot(protect);
    if (lp < 0 || !size || !(type & (MEM_COMMIT | MEM_RESERVE))) {
        done(c, lp < 0 ? STATUS_INVALID_PAGE_PROTECTION : STATUS_INVALID_PARAMETER);
        return;
    }
    if (base && base < GRAN) {          /* (an address in the first 64 KiB: refused, as Windows 8 and later do; the
                                           null page's old trick, base 1 (otvdm's DOS memory at 0, 0218): it then
                                           takes memory elsewhere) */
        done(c, 0xC00000F0u);           /* STATUS_INVALID_PARAMETER_2 */
        return;
    }
    if (type & MEM_RESERVE) {           /* (a reservation starts on 64 KiB) */
        uint64_t end = base + size;
        base &= ~(GRAN - 1);
        size = ((end - base) + 0xFFF) & ~0xFFFull;
    } else {
        uint64_t end = (base + size + 0xFFF) & ~0xFFFull;
        base &= ~0xFFFull;
        size = end - base;
    }
    int prot = type & MEM_COMMIT ? lp : PROT_NONE;
    if (traced("vm"))
        fprintf(stderr, "not: %d/%d vm alloc %#llx+%#llx type %#x protect %#x\n", c->q.pid, c->q.tid,
                (unsigned long long)base, (unsigned long long)size, type, protect);
    if (traced("vmstack"))     /* (NOT_TRACE=vmstack: who allocates: the first return addresses in modules on the stack, 0153) */
        vm_stack_log(c, "vmstack", base, size);
    c->v[0] = base;
    c->v[1] = size;
    c->v[2] = type;
    c->v[3] = protect;
    if (other) {
        c->v[5] = size + GRAN;
        c->v[7] = (uint64_t)other;
        c->v[9] = !base ? 0 : (type & MEM_RESERVE) ? 1 : 2;
        remote_run(other, c, ralloc_go);
        return;
    }
    if (!base) {
        c->v[5] = size + GRAN;
        delegate(c, alloc_mapped_anywhere, L_mmap, 0, c->v[5], (uint64_t)prot,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, (uint64_t)-1, 0);
    } else if (type & MEM_RESERVE) {
        delegate(c, alloc_mapped_at, L_mmap, base, size, (uint64_t)prot,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, (uint64_t)-1, 0);
    } else {                            /* commit inside a reservation */
        delegate(c, alloc_committed, L_mprotect, base, size, (uint64_t)prot, 0, 0, 0);
    }
}

/* ---- NtFreeVirtualMemory(process, *base, *size, type) ---- */

static void free_done(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, from_errno(r));
        return;
    }
    if (c->v[2] & MEM_RELEASE) {
        struct res *x = res_find(c->q.pid, c->v[0]);
        if (x && x->base == c->v[0])
            x->pid = 0;
    }
    alloc_finish(c, c->v[0], c->v[1]);
}

void nt_free_virtual_memory(struct call *c)
{
    uint64_t base = 0, size = 0;
    if (arg(c, 0) != (uint64_t)-1 && proc_mem(c, 1))      /* (a process made, not started yet) */
        return;
    int other = other_process(c), pid = other > 0 ? other : c->q.pid;
    if (other < 0) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    c->v[7] = (uint64_t)pid;
    if (peek(c->q.pid, arg(c, 1), &base, 8) || peek(c->q.pid, arg(c, 2), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint32_t type = (uint32_t)arg(c, 3);
    c->v[2] = type;
    if (type & MEM_RELEASE) {
        struct res *x = res_find(pid, base);
        if (!x || (size == 0 && x->base != base)) {
            done(c, STATUS_MEMORY_NOT_ALLOCATED);
            return;
        }
        if (!size) {
            base = x->base;
            size = x->size;
        }
        c->v[0] = base & ~0xFFFull;
        c->v[1] = (size + 0xFFF) & ~0xFFFull;
        /* (alloc_finish writes base and size back through arguments 1 and 3: point 3 at 2) */
        c->q.arg[3] = c->q.arg[2];
        if (other) {
            remote_run(other, c, rfree_go);
            return;
        }
        delegate(c, free_done, L_munmap, c->v[0], c->v[1], 0, 0, 0, 0);
        return;
    }
    if (type & MEM_DECOMMIT) {
        uint64_t end = (base + size + 0xFFF) & ~0xFFFull;
        c->v[0] = base & ~0xFFFull;
        c->v[1] = end - c->v[0];
        if (traced("vmstack"))
            vm_stack_log(c, "vmdecommit", c->v[0], c->v[1]);
        c->q.arg[3] = c->q.arg[2];
        if (other) {
            remote_run(other, c, rfree_go);
            return;
        }
        delegate(c, free_done, L_mmap, c->v[0], c->v[1], PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, (uint64_t)-1, 0);
        return;
    }
    done(c, STATUS_INVALID_PARAMETER);
}

/* ---- NtProtectVirtualMemory(process, *base, *size, new, *old) ---- */

static void protect_done(struct call *c, int64_t r)
{
    if (r < 0) {
        done(c, r == -12 ? STATUS_MEMORY_NOT_ALLOCATED : from_errno(r));
        return;
    }
    uint32_t old = (uint32_t)c->v[2];
    if (poke(c->q.pid, arg(c, 4), &old, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    alloc_finish(c, c->v[0], c->v[1]);
}

void nt_protect_virtual_memory(struct call *c)
{
    uint64_t base = 0, size = 0;
    if (arg(c, 0) != (uint64_t)-1 && proc_mem(c, 2))      /* (a process made, not started yet) */
        return;
    int other = other_process(c), pid = other > 0 ? other : c->q.pid;
    if (other < 0) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (peek(c->q.pid, arg(c, 1), &base, 8) || peek(c->q.pid, arg(c, 2), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    int lp = linux_prot((uint32_t)arg(c, 3));
    if (lp < 0) {
        done(c, STATUS_INVALID_PAGE_PROTECTION);
        return;
    }
    uint64_t end = (base + size + 0xFFF) & ~0xFFFull, lo, hi;
    if (traced("vm"))
        fprintf(stderr, "not: %d/%d vm protect %#llx+%#llx %#x\n", c->q.pid, c->q.tid, (unsigned long long)base,
                (unsigned long long)size, (uint32_t)arg(c, 3));
    c->v[0] = base & ~0xFFFull;
    c->v[1] = end - c->v[0];
    char perms[5] = "---p";
    int mapped = 0, file = 0;
    region(pid, c->v[0], &lo, &hi, perms, &mapped, &file);
    c->v[2] = mapped ? nt_prot(perms) : 0x01;
    if (!mapped && getenv("NOT_MAPS_CHECK"))   /* (0150: maps said "not mapped"; mprotect's answer says if it was) */
        fprintf(stderr, "not: %d/%d: protect %#llx: not in maps (a gap %#llx-%#llx)\n", c->q.pid, c->q.tid,
                (unsigned long long)c->v[0], (unsigned long long)lo, (unsigned long long)hi);
    c->q.arg[3] = c->q.arg[2];          /* (alloc_finish: base through 1, size through 3) */
    if (other) {
        c->v[3] = (uint64_t)lp;
        remote_run(other, c, rprot_go);
        return;
    }
    delegate(c, protect_done, L_mprotect, c->v[0], c->v[1], (uint64_t)lp, 0, 0, 0);
}

/* the PE image ADDR is in, when NOT has no record of it (the program's own, peload's: anonymous memory, split
   by its sections' protections into several maps lines): the nearest start of a line in the same run of adjoining
   lines, up to ADDR, that holds a PE header whose SizeOfImage covers ADDR; 0 for none. Delphi's FindHInstance
   takes AllocationBase as the module of a class: from .text's own start, Inno Setup's "Resource TWizardForm
   not found" */
static uint64_t image_base(int pid, uint64_t addr)
{
    char path[64], line[512];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    uint64_t starts[64], prev_end = 0;
    int n = 0, found = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        if (sscanf(line, "%llx-%llx", &a, &b) < 2)
            continue;
        if (a != prev_end)
            n = 0;                      /* (a gap: a new run) */
        if (n < 64)
            starts[n++] = a;
        prev_end = b;
        if (addr < b) {
            found = addr >= a;
            break;
        }
    }
    fclose(f);
    for (int i = found ? n - 1 : -1; i >= 0; i--) {
        uint8_t h[0x40];
        uint32_t pe, sig, size;
        if (peek(pid, starts[i], h, sizeof h) || h[0] != 'M' || h[1] != 'Z')
            continue;
        pe = *(uint32_t *)(h + 0x3C);
        if (pe > 0x1000 || peek(pid, starts[i] + pe, &sig, 4) || sig != 0x4550 ||
            peek(pid, starts[i] + pe + 24 + 56, &size, 4))
            continue;
        if (addr < starts[i] + size)
            return starts[i];
    }
    return 0;
}

/* ---- NtQueryVirtualMemory(process, base, class, info, length, retlen) ---- */

void nt_query_virtual_memory(struct call *c)
{
    uint64_t addr = arg(c, 1), info = arg(c, 3), len = arg(c, 4), retlen = arg(c, 5);
    if (arg(c, 0) != (uint64_t)-1 && proc_mem(c, 3))      /* (a process made, not started yet) */
        return;
    int other = other_process(c), pid = other > 0 ? other : c->q.pid;
    if (other < 0) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 2) != 0) {               /* (MemoryBasicInformation only) */
        if ((uint32_t)arg(c, 2) < 1000)  /* (1000, 1001: Wine's own MemoryWineUnixFuncs, MemoryWineUnixWow64Funcs, which
                                               its wow64 asks: none, as Windows answers) */
            fprintf(stderr, "not: NtQueryVirtualMemory: class %#x not implemented\n", (uint32_t)arg(c, 2));
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    uint64_t lo, hi;
    char perms[5] = "---p";
    int mapped = 0, file = 0;
    if (region(pid, addr, &lo, &hi, perms, &mapped, &file) < 0) {
        done(c, STATUS_UNSUCCESSFUL);
        return;
    }
    uint8_t b[0x30] = { 0 };
    uint64_t page = addr & ~0xFFFull;
    struct res *x = res_find(pid, addr);
    *(uint64_t *)(b + 0x00) = page;                             /* BaseAddress */
    *(uint64_t *)(b + 0x18) = hi - page;                        /* RegionSize */
    if (!mapped) {
        *(uint32_t *)(b + 0x20) = MEM_FREE;                     /* State */
        *(uint32_t *)(b + 0x24) = 0x01;                         /* Protect: PAGE_NOACCESS */
    } else {
        uint32_t prot = nt_prot(perms);
        *(uint64_t *)(b + 0x08) = x ? x->base : lo;             /* AllocationBase */
        *(uint32_t *)(b + 0x10) = x ? x->prot : prot;           /* AllocationProtect */
        int reserved = x && !strncmp(perms, "---", 3);
        *(uint32_t *)(b + 0x20) = reserved ? MEM_RESERVE : MEM_COMMIT;
        *(uint32_t *)(b + 0x24) = reserved ? 0 : prot;
        *(uint32_t *)(b + 0x28) = file ? MEM_MAPPED : MEM_PRIVATE;
        if (x && x->base + x->size < hi)
            *(uint64_t *)(b + 0x18) = x->base + x->size - page;
        uint64_t ib;
        if (!x && !file && (ib = image_base(pid, addr))) {
            *(uint64_t *)(b + 0x08) = ib;
            *(uint32_t *)(b + 0x10) = 0x80;                     /* PAGE_EXECUTE_WRITECOPY, as an image's */
            *(uint32_t *)(b + 0x28) = MEM_IMAGE;
        }
    }
    done(c, out(c, info, len, b, sizeof b, retlen ? retlen : 0));
}

void nt_flush_instruction_cache(struct call *c)
{
    done(c, STATUS_SUCCESS);
}

/* NtLockVirtualMemory / NtUnlockVirtualMemory(process, *base, *size, type): VirtualLock's, a range kept in memory
   (KeePassXC's and Botan's secrets). NOT, another process, cannot pin the caller's pages; a lock's only promise is
   that the pages stay resident while it runs, which a host that does not swap them out keeps: success, the range
   rounded to its pages and given back as Windows does */
static void nt_lock_range(struct call *c)
{
    uint64_t base = 0, size = 0;
    if (!arg(c, 1) || !arg(c, 2) || peek(c->q.pid, arg(c, 1), &base, 8) || peek(c->q.pid, arg(c, 2), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (!size) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    uint64_t lo = base & ~0xfffull, hi = (base + size + 0xfff) & ~0xfffull;
    size = hi - lo;
    if (poke(c->q.pid, arg(c, 1), &lo, 8) || poke(c->q.pid, arg(c, 2), &size, 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

void nt_lock_virtual_memory(struct call *c)
{
    nt_lock_range(c);
}

void nt_unlock_virtual_memory(struct call *c)
{
    nt_lock_range(c);
}

/* NtFlushVirtualMemory(process, *base, *size, iosb): a file view's pages to its file. NOT's views of files
   write through the host's page cache, which reaches the file by itself: success, the range as asked */
void nt_flush_virtual_memory(struct call *c)
{
    struct { uint32_t st, pad; uint64_t info; } io = { STATUS_SUCCESS, 0, 0 };
    if (arg(c, 3) && poke(c->q.pid, arg(c, 3), &io, sizeof io)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}
