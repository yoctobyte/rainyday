/* NOT: processes made by others (CreateProcess; ticket 0084 M4). ReactOS's kernel32 makes one as NT's
   kernel lets it: NtCreateProcessEx (from an image section), then into the new process its parameters, its
   environment and PEB fields (NtAllocateVirtualMemory, NtWriteVirtualMemory), its standard handles
   (NtDuplicateObject), a stack and its first thread (NtCreateThread, suspended), CSR told, NtResumeThread.

   Here: NtCreateProcessEx forks NOT; the child waits on a pipe. What kernel32 writes into the process
   meanwhile NOT keeps (its memory: regions at stand-in addresses, the PEB's among them); handles duplicated
   into it are in its own handle table already (its pid is its own from the start: ClientId is right). The
   resume: its parameters (with the environment after them) to a file, the files its handles name (the
   parent's descriptors, pidfd_getfd) and its standard ones (the parent's 0, 1, 2) told the child, which
   takes them and execs the image: peload builds the process from those parameters (PELOAD_PARAMS).

   A process handle: waited on (signaled when it is gone), its exit status (NtTerminateProcess's, else from
   Linux's wait), terminated (SIGKILL), its memory read and written while it runs (peek, poke). The main
   thread's handle: as the process's (x[2] the record). bInheritHandles: the parent's handles marked OBJ_INHERIT
   copied in at their values (files: their fds taken as it starts). Not yet: memory allocated in a running
   process, jobs. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include "not.h"

#define STATUS_PROCESS_IS_TERMINATING 0xC000010Au
#define STATUS_INVALID_PARAMETER_ 0xC000000Du
#define PEB_AT 0x7FFDF000ull            /* (the PEB's stand-in address, while the process waits) */
#define PEB32_AT (PEB_AT + 0x1000)      /* (a 32-bit parent's: as Wine's wow64 puts a PEB32, after the PEB) */
#define MEM_AT 0x10000000ull            /* (its allocations' from here) */
#define NGO 64

enum { PR_PENDING, PR_RUNNING, PR_GONE };
struct rgn {
    struct rgn *next;
    uint64_t base, size;
    uint8_t *data;                      /* (0 till written: zeros) */
    uint32_t prot;                      /* (its PAGE_* protection: the child maps it so) */
    int patch;                          /* (1: bytes written into what the child will have: its image, ntdll (0237)) */
};
struct nproc {
    struct nproc *next;
    int refs;                           /* handles: the process's, its main thread's */
    int pid, parent, state;
    int go;                             /* (pending: the pipe the child waits on) */
    uint32_t code;                      /* its exit status (STATUS_PENDING while it runs) */
    int coded;                          /* (told by its NtTerminateProcess) */
    char *image;                        /* the image's Linux path */
    struct rgn *mem;
    uint64_t next_at;
    int wow;                            /* (made by a 32-bit program's kernel32, 0200: its PEB32 at PEB32_AT, the
                                           parameters it writes in i386's layout) */
    int win16;                          /* (a Win16 program's, 0218: otvdm's image, its name put in front) */
    int adopted;                        /* (a process's record of itself, not one NOT made: its own handle, Crashpad's
                                           OpenProcess(itself) given to its handler; ended by process_gone) */
};
static struct nproc *procs;

/* what the child is told: the parameters' file, the descriptors it takes (process, its fd, the child's) */
struct go {
    char params[96];
    char mem[96];                       /* (its memory file: what it was given and written, 0237; "" none) */
    int n;
    struct fdmove f[NGO];
};

static void proc_put(struct nproc *p)
{
    if (--p->refs > 0)
        return;
    if (p->state == PR_PENDING) {       /* (never started: the waiting child ended) */
        kill(p->pid, SIGKILL);
        waitpid(p->pid, 0, 0);
        close(p->go);
        process_gone(p->pid);
    }
    if (p->state == PR_RUNNING)         /* (it runs on: reaped by no one here then; Linux's init does) */
        return;                         /* (kept, refs 0, till it is gone: procs_tick) */
    while (p->mem) {
        struct rgn *r = p->mem;
        p->mem = r->next;
        free(r->data);
        free(r);
    }
    for (struct nproc **pp = &procs; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    free(p->image);
    free(p);
}

/* a handle's process record (a process handle, or its main thread's); 0: neither */
static struct nproc *rec_of(struct handle *h)
{
    if (h && h->kind == H_PROCESS)
        return (struct nproc *)(uintptr_t)h->x[0];
    if (h && h->kind == H_THREAD && h->x[2])
        return (struct nproc *)(uintptr_t)h->x[2];
    return 0;
}

static struct nproc *proc_of(struct call *c, uint64_t h)
{
    return h == (uint64_t)-1 ? 0 : rec_of(handle_get(c->q.pid, h, H_PROCESS));
}

void proc_handle_close(struct handle *h)
{
    struct nproc *p = rec_of(h);
    h->x[0] = h->kind == H_PROCESS ? 0 : h->x[0];
    h->x[2] = 0;
    if (p)
        proc_put(p);
}

void proc_handle_dup(struct handle *h)
{
    struct nproc *p = rec_of(h);
    if (p)
        p->refs++;
}

int proc_handle_signaled(struct handle *h)
{
    struct nproc *p = rec_of(h);
    return p && p->state == PR_GONE;
}

/* the pid a process handle names (-1: the caller's; pending ones too: the child's); 0: not a process */
int proc_handle_pid(int pid, uint64_t h)
{
    if (h == (uint64_t)-1)
        return pid;
    struct nproc *p = rec_of(handle_get(pid, h, H_PROCESS));
    return p && p->state != PR_GONE ? p->pid : 0;
}

static void ended(struct nproc *p, uint32_t code);

/* a handle to the caller's own process (a real one: its record's pid its own) */
int proc_handle_is_self(int pid, uint64_t h)
{
    struct handle *hh = h && h < 0x100000000ull ? handle_get(pid, h, H_PROCESS) : 0;
    struct nproc *p = hh && hh->kind == H_PROCESS ? (struct nproc *)(uintptr_t)hh->x[0] : 0;
    return p && p->pid == pid && p->state == PR_RUNNING;
}

/* a handle to another process NOT has a record of (one it started, kept while it runs or a handle to it is held:
   OpenProcess by its id, as Git's waitpid does for a child it started); 0: none such */
uint64_t proc_open_handle(int pid, uint64_t ntid, uint32_t access)
{
    struct nproc *p = procs;
    while (p && !(NT_ID(p->pid) == ntid && (p->state == PR_RUNNING || p->refs > 0)))
        p = p->next;
    if (!p)
        return 0;
    struct handle *h;
    uint64_t hv = handle_new(pid, H_PROCESS, &h);
    if (!hv)
        return 0;
    h->x[0] = (uint64_t)(uintptr_t)p;
    h->access = access;
    p->refs++;
    return hv;
}

/* a real handle to the caller's own process (OpenProcess of itself, the pseudo-handle duplicated): the record NOT
   made it with, else one of its own; 0: none to give */
uint64_t proc_self_handle(int pid, uint32_t access, struct handle **out)
{
    struct nproc *p = procs;
    while (p && !(p->pid == pid && p->state == PR_RUNNING))
        p = p->next;
    if (!p) {
        if (!(p = calloc(1, sizeof *p)))
            return 0;
        p->pid = pid, p->state = PR_RUNNING, p->go = -1, p->adopted = 1, p->code = STATUS_PENDING;
        p->next = procs;
        procs = p;
    }
    struct handle *h;
    uint64_t hv = handle_new(pid, H_PROCESS, &h);
    if (!hv) {
        if (p->adopted && !p->refs) {
            p->refs = 1;
            p->state = PR_GONE;
            proc_put(p);
        }
        return 0;
    }
    h->x[0] = (uint64_t)(uintptr_t)p;
    h->access = access;
    p->refs++;
    if (out)
        *out = h;
    return hv;
}

/* a process ended: its own records (adopted) ended with it, its status as its NtTerminateProcess said */
void procs_process_gone(int pid)
{
    for (struct nproc *p = procs, *nx; p; p = nx) {
        nx = p->next;
        if (p->pid != pid || !p->adopted || p->state != PR_RUNNING)
            continue;
        ended(p, 0);
        if (p->refs <= 0) {
            p->refs = 1;
            proc_put(p);
        }
    }
}

int proc_is_pending(int pid)
{
    for (struct nproc *p = procs; p; p = p->next)
        if (p->pid == pid && p->state == PR_PENDING)
            return 1;
    return 0;
}

/* ---- the end: its own NtTerminateProcess (its status), Linux's wait ---- */

static void ended(struct nproc *p, uint32_t code)
{
    if (p->state == PR_GONE)
        return;
    if (!p->coded)
        p->code = code;
    p->state = PR_GONE;
    if (p->go >= 0)
        close(p->go), p->go = -1;
    waits_wake(0);
}

void proc_exiting(int pid, uint32_t code)
{
    for (struct nproc *p = procs; p; p = p->next)
        if (p->pid == pid && p->state == PR_RUNNING)
            p->code = code, p->coded = 1;
}

void procs_tick(void)
{
    for (struct nproc *p = procs, *nx; p; p = nx) {
        nx = p->next;
        if (p->state != PR_RUNNING)
            continue;
        int st;
        if (waitpid(p->pid, &st, WNOHANG) != p->pid)
            continue;
        process_gone(p->pid);           /* (its handles: as NtTerminateProcess's; again: nothing) */
        ended(p, WIFEXITED(st) ? (uint32_t)WEXITSTATUS(st) : 0xC000013Au /* STATUS_CONTROL_C_EXIT */);
        if (p->refs <= 0) {
            p->refs = 1;
            proc_put(p);
        }
    }
}

/* ---- NtCreateProcessEx(handle*, access, oa, parent, flags, section, debug port, exception port, in job);
   NtCreateProcess(handle*, access, oa, parent, inherit handles, section, debug port, exception port) ---- */

/* a UNICODE_STRING of the parameters' file (x64's, offsets) as UTF-8 */
static void params_str(const uint8_t *b, size_t len, unsigned at, char *out, size_t n)
{
    uint16_t l = *(const uint16_t *)(b + at);
    uint64_t o = *(const uint64_t *)(b + at + 8);
    size_t k = 0;
    if (o && o + l <= len)
        for (const uint16_t *w = (const uint16_t *)(b + o); l >= 2 && k + 4 < n; w++, l -= 2) {
            unsigned u = *w;
            if (u < 0x80)
                out[k++] = (char)u;
            else if (u < 0x800)
                out[k++] = (char)(0xC0 | u >> 6), out[k++] = (char)(0x80 | (u & 0x3F));
            else
                out[k++] = (char)(0xE0 | u >> 12), out[k++] = (char)(0x80 | (u >> 6 & 0x3F)),
                out[k++] = (char)(0x80 | (u & 0x3F));
        }
    out[k] = 0;
}

/* a DOS program's process (0218): the runner, given the program's Linux path, its command line and the current
   directory (both Windows'), from its parameters */
static void dos_exec(const char *image, const char *params)
{
    static uint8_t b[0x10000];
    static char cmd[8192], cwd[2048];
    int fd = open(params, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b);
    if (fd >= 0)
        close(fd);
    unlink(params);
    if (n < 0x100)
        _exit(127);
    params_str(b, (size_t)n, 0x70, cmd, sizeof cmd);    /* CommandLine */
    params_str(b, (size_t)n, 0x38, cwd, sizeof cwd);    /* CurrentDirectory.DosPath */
    const char *r = dos_runner();
    if (!r)
        _exit(127);
    char *argv[] = { (char *)r, (char *)image, cmd, cwd, 0 };
    execv(r, argv);
    _exit(127);
}

static void child_wait(int rfd, const char *image, int dos)
{
    struct go g;
    size_t got = 0;
    while (got < sizeof g) {
        ssize_t n = read(rfd, (char *)&g + got, sizeof g - got);
        if (n <= 0)
            _exit(127);
        got += (size_t)n;
    }
    int tmp[NGO];
    for (int k = 0; k < g.n && k < NGO; k++) {
        int pf = (int)syscall(SYS_pidfd_open, g.f[k].pid, 0);
        int x = pf < 0 ? -1 : (int)syscall(SYS_pidfd_getfd, pf, g.f[k].fd, 0);
        if (pf >= 0)
            close(pf);
        if (x < 0)
            x = open("/dev/null", O_RDWR);
        tmp[k] = fcntl(x, F_DUPFD, 3 + NGO);    /* (above every target: none overwritten before it is moved) */
        close(x);
    }
    for (int k = 0; k < g.n && k < NGO; k++)
        dup2(tmp[k], g.f[k].to);
    struct rlimit rl;
    int top = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 65536 ? (int)rl.rlim_cur : 65536;
    for (int fd = 0; fd < top; fd++) {  /* (NOT's own: not the program's) */
        int keep = 0;
        for (int k = 0; k < g.n && !keep; k++)
            keep = g.f[k].to == fd;
        if (!keep)
            close(fd);
    }
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);
    signal(SIGPIPE, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    if (dos)
        dos_exec(image, g.params);
    setenv("PELOAD_PARAMS", g.params, 1);
    if (g.mem[0])
        setenv("PELOAD_MEM", g.mem, 1);
    char *argv[] = { (char *)image, 0 };
    execv(image, argv);
    /* (an image without its x bit, as a program writes one and starts it (Inno Setup's .tmp): Windows asks for
       none; peload runs it, as exec does an MZ file) */
    const char *pl = getenv("NOT_PELOAD") ? getenv("NOT_PELOAD") : "/usr/lib/not/peload";
    char *pargv[] = { (char *)pl, (char *)image, 0 };
    execv(pl, pargv);
    _exit(127);
}

static void create(struct call *c, int inherit)
{
    struct handle *s = handle_get(c->q.pid, arg(c, 5), H_SECTION);
    if (!s || !s->x[0] || !s->path) {
        done(c, s ? STATUS_INVALID_PARAMETER_ : STATUS_INVALID_HANDLE);
        return;
    }
    struct nproc *p = calloc(1, sizeof *p);
    struct rgn *peb = calloc(1, sizeof *peb);
    int pf[2] = { -1, -1 };
    if (!p || !peb || !(p->image = strdup(s->path)) || pipe2(pf, O_CLOEXEC) < 0) {
        if (p)
            free(p->image);
        free(p);
        free(peb);
        done(c, STATUS_NO_MEMORY);
        return;
    }
    fflush(0);
    pid_t pid = fork();
    if (pid < 0) {
        close(pf[0]), close(pf[1]);
        free(p->image), free(p), free(peb);
        done(c, STATUS_NO_MEMORY);
        return;
    }
    if (pid == 0) {
        close(pf[1]);
        child_wait(pf[0], p->image, s->x[0] == 2);
    }
    close(pf[0]);
    if (inherit)                        /* (bInheritHandles: its inheritable handles, at their values) */
        handles_inherit(c->q.pid, pid);
    p->pid = pid, p->parent = c->q.pid, p->state = PR_PENDING, p->go = pf[1];
    p->code = STATUS_PENDING;
    p->next_at = MEM_AT;
    p->wow = wow_process(c);
    p->win16 = s->x[0] == 3;
    peb->base = PEB_AT, peb->size = p->wow ? 0x2000 : 0x1000;
    {                                   /* ImageBaseAddress: where peload will map it, its base (0237: a sandbox
                                           reads it, to find the child's image) */
        uint8_t h[0x200];
        int fd = open(p->image, O_RDONLY | O_CLOEXEC);
        ssize_t got = fd < 0 ? -1 : pread(fd, h, sizeof h, 0);
        if (fd >= 0)
            close(fd);
        uint32_t pe = got >= 0x40 ? *(uint32_t *)(h + 0x3C) : 0;
        if (pe && pe + 0x38 <= (uint32_t)got && !memcmp(h + pe, "PE\0\0", 4) && (peb->data = calloc(1, peb->size))) {
            int is32 = *(uint16_t *)(h + pe + 24) == 0x10B;
            uint64_t want = is32 ? *(uint32_t *)(h + pe + 24 + 28) : *(uint64_t *)(h + pe + 24 + 24);
            if (p->wow && is32)
                *(uint32_t *)(peb->data + 0x1000 + 0x08) = (uint32_t)want;
            else if (!is32)
                *(uint64_t *)(peb->data + 0x10) = want;
        }
    }
    p->mem = peb;
    p->next = procs;
    procs = p;
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_PROCESS, &h);
    if (!hv) {
        p->refs = 1;
        proc_put(p);
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = (uint64_t)(uintptr_t)p;
    h->access = (uint32_t)arg(c, 1);
    p->refs = 1;
    uint64_t pa = PEB_AT;               /* (the PEB's address: kernel32 finds it in its TEB's ArbitraryUserPointer) */
    if (c->q.teb)
        poke(c->q.pid, c->q.teb + 0x28, &pa, 8);
    uint32_t off = 0, pa32 = (uint32_t)PEB32_AT;     /* (a 32-bit kernel32's: its TEB32's ArbitraryUserPointer) */
    if (p->wow && c->q.teb && !peek(c->q.pid, c->q.teb + 0x180C, &off, 4) && off)
        poke(c->q.pid, c->q.teb + off + 0x14, &pa32, 4);
    if (verbose)
        fprintf(stderr, "not: process %d made (%s), waiting\n", pid, p->image);
    done(c, poke(c->q.pid, arg(c, 0), &hv, c->wow ? 4 : 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_create_process_ex(struct call *c) { create(c, ((uint32_t)arg(c, 4) & 4) != 0); }
void nt_create_process(struct call *c) { create(c, (uint8_t)arg(c, 4) != 0); }

/* ---- its memory while it waits ---- */

static struct rgn *rgn_at(struct nproc *p, uint64_t a, uint64_t n)
{
    for (struct rgn *r = p->mem; r; r = r->next)
        if (!r->patch && a >= r->base && a - r->base <= r->size && n <= r->size - (a - r->base))
            return r;
    return 0;
}

/* what the child will have beyond its given regions (0237): its image and ntdll, at their bases as its parent's
   (peload maps each at its own base, so one address in every process, as Windows' one base per boot). Read from
   the parent's copy with what was written over it; written: a patch, put in by peload before the child runs */
static void patches_over(struct nproc *p, uint64_t a, uint8_t *buf, uint64_t n)
{
    struct rgn *v[256];
    int k = 0;
    for (struct rgn *r = p->mem; r && k < 256; r = r->next)
        if (r->patch && r->base < a + n && a < r->base + r->size)
            v[k++] = r;
    while (k-- > 0) {                   /* (oldest first: the list is newest first) */
        struct rgn *r = v[k];
        uint64_t lo = r->base > a ? r->base : a, hi = r->base + r->size < a + n ? r->base + r->size : a + n;
        memcpy(buf + (lo - a), r->data + (lo - r->base), hi - lo);
    }
}

static int parents_has(struct nproc *p, uint64_t a, uint64_t n)
{
    uint8_t b;
    return n && !peek(p->parent, a, &b, 1) && !peek(p->parent, a + n - 1, &b, 1);
}

static int mem_write(struct nproc *p, uint64_t a, const void *buf, uint64_t n)
{
    struct rgn *r = rgn_at(p, a, n);
    if (!r) {
        if (!parents_has(p, a, n) || n > 0x100000 || !(r = calloc(1, sizeof *r)) || !(r->data = malloc(n))) {
            free(r);
            return -1;
        }
        memcpy(r->data, buf, n);
        r->base = a, r->size = n, r->patch = 1, r->next = p->mem, p->mem = r;
        return 0;
    }
    if (!r->data && !(r->data = calloc(1, r->size)))
        return -1;
    memcpy(r->data + (a - r->base), buf, n);
    return 0;
}

static int mem_read(struct nproc *p, uint64_t a, void *buf, uint64_t n)
{
    struct rgn *r = rgn_at(p, a, n);
    if (!r) {
        if (!parents_has(p, a, n) || peek(p->parent, a, buf, n))
            return -1;
        patches_over(p, a, buf, n);
        return 0;
    }
    if (r->data)
        memcpy(buf, r->data + (a - r->base), n);
    else
        memset(buf, 0, n);
    return 0;
}

/* NtAllocateVirtualMemory(process, *base, zerobits, *size, type, protect), NtFreeVirtualMemory(process, *base,
   *size, type), NtProtectVirtualMemory(process, *base, *size, new, *old), NtQueryVirtualMemory: a waiting
   process's (1: answered) */
int proc_mem(struct call *c, int op)
{
    struct nproc *p = proc_of(c, arg(c, 0));
    if (!p)
        return 0;
    if (p->state != PR_PENDING) {       /* (running: its own threads do it, nt_mem.c) */
        if (p->state != PR_GONE)
            return 0;
        done(c, STATUS_PROCESS_IS_TERMINATING);
        return 1;
    }
    uint64_t base = 0, size = 0;
    if (op != 3 && (peek(c->q.pid, arg(c, 1), &base, 8) || peek(c->q.pid, arg(c, op == 0 ? 3 : 2), &size, 8))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return 1;
    }
    if (op == 0) {                      /* allocate: a new region, or one (part of one) it has */
        size = (size + 0xFFF) & ~0xFFFull;
        if (!size) {
            done(c, STATUS_INVALID_PARAMETER_);
            return 1;
        }
        if (base) {
            uint64_t b = base & ~0xFFFull;
            struct rgn *have = rgn_at(p, b, size);
            if (have && (arg(c, 4) & 0x1000))   /* (MEM_COMMIT into a reserved region: its protection the commit's:
                                                   Chromium's sandbox reserves its thunks PAGE_NOACCESS, commits them
                                                   PAGE_EXECUTE_READWRITE, then writes; kept NOACCESS, WriteProcessMemory
                                                   refused the write, SpawnTarget's ResultCode 40, 0232) */
                have->prot = (uint32_t)arg(c, 5);
            if (!have) {
                struct rgn *r = calloc(1, sizeof *r);
                if (!r) {
                    done(c, STATUS_NO_MEMORY);
                    return 1;
                }
                r->base = b, r->size = size, r->prot = (uint32_t)arg(c, 5), r->next = p->mem, p->mem = r;
            }
            base = b;
        } else {
            struct rgn *r = calloc(1, sizeof *r);
            if (!r) {
                done(c, STATUS_NO_MEMORY);
                return 1;
            }
            r->base = p->next_at, r->size = size, r->prot = (uint32_t)arg(c, 5), r->next = p->mem, p->mem = r;
            base = r->base;
            p->next_at = (p->next_at + size + 0xFFFF) & ~0xFFFFull;
        }
        if (poke(c->q.pid, arg(c, 1), &base, 8) || poke(c->q.pid, arg(c, 3), &size, 8)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return 1;
        }
        done(c, STATUS_SUCCESS);
        return 1;
    }
    if (op == 1) {                      /* free: its region dropped, if it is one */
        for (struct rgn **pp = &p->mem; *pp; pp = &(*pp)->next)
            if (!(*pp)->patch && (*pp)->base == base && base != PEB_AT) {
                struct rgn *r = *pp;
                *pp = r->next;
                free(r->data);
                free(r);
                break;
            }
        done(c, STATUS_SUCCESS);
        return 1;
    }
    if (op == 2) {                      /* protect: as asked (kept: the child maps it so) */
        struct rgn *r = rgn_at(p, base, 1);
        uint32_t old = r && r->prot ? r->prot : 4;      /* (PAGE_READWRITE) */
        if (!r && parents_has(p, base, 1))
            old = 0x20;                 /* (its image's or ntdll's, 0237: PAGE_EXECUTE_READ; peload keeps the
                                           section's own protection around a patch) */
        else if (!r) {
            done(c, 0xC0000045u /* STATUS_INVALID_PAGE_PROTECTION */);
            return 1;
        }
        if (r)
            r->prot = (uint32_t)arg(c, 3);
        done(c, arg(c, 4) && poke(c->q.pid, arg(c, 4), &old, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        return 1;
    }
    done(c, STATUS_NOT_IMPLEMENTED);    /* (query) */
    return 1;
}

/* NtReadVirtualMemory / NtWriteVirtualMemory(process, base, buffer, size, *done) */
static void rw(struct call *c, int write)
{
    uint64_t a = arg(c, 1), buf = arg(c, 2), n = arg(c, 3);
    int pid = c->q.pid;
    struct nproc *p = proc_of(c, arg(c, 0));
    if (arg(c, 0) != (uint64_t)-1 && !p) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (p && p->state == PR_GONE) {
        done(c, STATUS_PROCESS_IS_TERMINATING);
        return;
    }
    if (n > 0x1000000) {
        done(c, STATUS_INVALID_PARAMETER_);
        return;
    }
    uint8_t *tmp = malloc(n ? n : 1);
    if (!tmp) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    int bad;
    if (write)
        bad = peek(pid, buf, tmp, n) ||
              (p && p->state == PR_PENDING ? mem_write(p, a, tmp, n) : poke(p ? p->pid : pid, a, tmp, n));
    else
        bad = (p && p->state == PR_PENDING ? mem_read(p, a, tmp, n) : peek(p ? p->pid : pid, a, tmp, n)) ||
              poke(pid, buf, tmp, n);
    free(tmp);
    uint64_t did = bad ? 0 : n;
    if (arg(c, 4))
        poke(pid, arg(c, 4), &did, 8);
    done(c, bad ? 0x8000000Du /* STATUS_PARTIAL_COPY */ : STATUS_SUCCESS);
}

void nt_read_virtual_memory(struct call *c) { rw(c, 0); }
void nt_write_virtual_memory(struct call *c) { rw(c, 1); }

/* ---- its first thread: NtCreateThread(handle*, access, oa, process, *client id, context, initial teb,
   suspended) into a waiting process: recorded (it runs as the image's start, by peload) ---- */
int proc_create_thread(struct call *c)
{
    struct nproc *p = proc_of(c, arg(c, 3));
    if (!p)
        return 0;
    if (p->state != PR_PENDING)         /* (a running process: one of its threads makes it, nt_thread.c) */
        return 0;
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_THREAD, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return 1;
    }
    h->x[0] = (uint64_t)p->pid;         /* (its main thread: the process's pid) */
    h->x[2] = (uint64_t)(uintptr_t)p;
    p->refs++;
    uint64_t cid[2] = { NT_ID(p->pid), NT_ID(p->pid) };
    uint32_t cid32[2] = { (uint32_t)cid[0], (uint32_t)cid[1] };    /* (c->wow: NtWow64Call 5's, i386's layouts) */
    if ((arg(c, 4) && (c->wow ? poke(c->q.pid, arg(c, 4), cid32, 8) : poke(c->q.pid, arg(c, 4), cid, 16))) ||
        poke(c->q.pid, arg(c, 0), &hv, c->wow ? 4 : 8)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return 1;
    }
    done(c, STATUS_SUCCESS);
    return 1;
}

/* the parameters (the PEB's, as kernel32 wrote them: offsets, the environment apart) to a file, offsets
   throughout; 0, or an NTSTATUS */
/* a 32-bit kernel32's RTL_USER_PROCESS_PARAMETERS32 (b, len bytes, at pa in the process) in x64's layout: the
   0x3F0 bytes of its fields, then the 32-bit block whole (its strings' there); offsets throughout (flags: not
   normalized). 0: no memory */
#define PP64 0x3F0u
static uint8_t *params_widen(const uint8_t *b, uint32_t len, uint64_t pa, uint32_t *len64)
{
    uint8_t *w = calloc(1, PP64 + len);
    if (!w)
        return 0;
    uint32_t flags = *(uint32_t *)(b + 8);
    *(uint32_t *)(w + 0) = *(uint32_t *)(w + 4) = PP64 + len;
    *(uint32_t *)(w + 8) = flags & ~1u;
    *(uint32_t *)(w + 0xC) = *(uint32_t *)(b + 0xC);
    static const uint8_t h[][2] = { { 0x10, 0x10 }, { 0x18, 0x20 }, { 0x1C, 0x28 }, { 0x20, 0x30 } };
    for (unsigned i = 0; i < 4; i++) {  /* ConsoleHandle, StandardInput, Output, Error: as handles widen */
        uint32_t v = *(uint32_t *)(b + h[i][0]);
        *(uint64_t *)(w + h[i][1]) = v >= 0xFFFFFFF0u ? (uint64_t)(int32_t)v : v;
    }
    *(uint32_t *)(w + 0x18) = *(uint32_t *)(b + 0x14);              /* ConsoleFlags */
    memcpy(w + 0x88, b + 0x4C, 0x24);                               /* StartingX .. ShowWindowFlags */
    *(uint64_t *)(w + 0x80) = *(uint32_t *)(b + 0x48);              /* Environment: an address still */
    static const uint8_t str[][2] = { { 0x24, 0x38 }, { 0x30, 0x50 }, { 0x38, 0x60 }, { 0x40, 0x70 },
                                      { 0x70, 0xB0 }, { 0x78, 0xC0 }, { 0x80, 0xD0 }, { 0x88, 0xE0 } };
    for (unsigned i = 0; i < sizeof str / sizeof *str; i++) {
        uint32_t q = *(uint32_t *)(b + str[i][0] + 4);
        uint64_t o = flags & 1 ? (q >= pa && q < pa + len ? q - pa : 0) : (q < len ? q : 0);
        memcpy(w + str[i][1], b + str[i][0], 4);                    /* Length, MaximumLength */
        *(uint64_t *)(w + str[i][1] + 8) = o ? PP64 + o : 0;
    }
    memcpy(w + PP64, b, len);
    *len64 = PP64 + len;
    return w;
}

static uint32_t params_file(struct nproc *p, char *path, size_t n)
{
    uint64_t pa = 0;
    uint8_t head[0x100];
    if ((p->wow ? mem_read(p, PEB32_AT + 0x10, &pa, 4) : mem_read(p, PEB_AT + 0x20, &pa, 8)) || !pa ||
        mem_read(p, pa, head, sizeof head))
        return STATUS_INVALID_PARAMETER_;
    uint32_t len = *(uint32_t *)(head + 4), flags = *(uint32_t *)(head + 8);
    if (len < sizeof head || len > 0x100000)
        return STATUS_INVALID_PARAMETER_;
    uint8_t *b = malloc(len);
    if (!b || mem_read(p, pa, b, len)) {
        free(b);
        return STATUS_INVALID_PARAMETER_;
    }
    if (p->wow) {                       /* (i386's layout: x64's made, offsets) */
        uint8_t *w = params_widen(b, len, pa, &len);
        free(b);
        if (!(b = w))
            return STATUS_NO_MEMORY;
        flags = *(uint32_t *)(b + 8), pa = 0;
    }
    static const uint16_t strs[] = { 0x38, 0x50, 0x60, 0x70, 0xB0, 0xC0, 0xD0, 0xE0 };
    if (flags & 1)                      /* (normalized: pointers; offsets made) */
        for (unsigned i = 0; i < sizeof strs / sizeof *strs; i++) {
            uint64_t *q = (uint64_t *)(b + strs[i] + 8);
            *q = *q >= pa && *q < pa + len ? *q - pa : 0;
        }
    *(uint32_t *)(b + 8) = flags & ~1u;
    /* the environment: its block (to the empty string), after the parameters */
    uint64_t ea = *(uint64_t *)(b + 0x80);
    struct rgn *er = ea ? rgn_at(p, ea, 2) : 0;
    uint64_t elen = 0;
    if (er && er->data) {
        uint64_t max = er->size - (ea - er->base);
        const uint16_t *w = (const uint16_t *)(er->data + (ea - er->base));
        while (elen + 4 <= max && (w[elen / 2] || w[elen / 2 + 1]))
            elen += 2;
        elen = elen + 4 <= max ? elen + 4 : 0;
    }
    uint32_t eoff = (len + 7) & ~7u;
    *(uint64_t *)(b + 0x80) = elen ? eoff : 0;
    /* a Win16 program's (0218): run by otvdm, so its command line "C:\otvdm\otvdm.exe" "the program" its arguments,
       its image otvdm's; the strings after the environment */
    static uint16_t ncmd[4096], nimg[64];
    uint32_t ncl = 0, nil = 0;
    if (p->win16) {
        static const char ov[] = "C:\\otvdm\\otvdm.exe";
        const uint16_t *img = (const uint16_t *)(b + *(uint64_t *)(b + 0x68)), *cmd = (const uint16_t *)(b + *(uint64_t *)(b + 0x78));
        uint32_t il = *(uint64_t *)(b + 0x68) ? *(uint16_t *)(b + 0x60) / 2 : 0, cl = *(uint64_t *)(b + 0x78) ? *(uint16_t *)(b + 0x70) / 2 : 0, i = 0;
        if (cl && cmd[0] == '"') {      /* (its arguments: after the first word, quoted or not) */
            for (i = 1; i < cl && cmd[i] != '"'; i++)
                ;
            if (i < cl)
                i++;
        } else
            while (i < cl && cmd[i] != ' ' && cmd[i] != '\t')
                i++;
        for (const char *q = ov; *q; q++)
            nimg[nil++] = (uint8_t)*q;
        ncmd[ncl++] = '"';
        for (uint32_t k = 0; k < nil; k++)
            ncmd[ncl++] = nimg[k];
        ncmd[ncl++] = '"', ncmd[ncl++] = ' ', ncmd[ncl++] = '"';
        for (uint32_t k = 0; k < il && ncl < 2000; k++)
            ncmd[ncl++] = img[k];
        ncmd[ncl++] = '"';
        for (; i < cl && ncl < 4000; i++)
            ncmd[ncl++] = cmd[i];
        uint64_t at = eoff + elen;
        *(uint16_t *)(b + 0x70) = (uint16_t)(ncl * 2), *(uint16_t *)(b + 0x72) = (uint16_t)(ncl * 2 + 2);
        *(uint64_t *)(b + 0x78) = at;
        *(uint16_t *)(b + 0x60) = (uint16_t)(nil * 2), *(uint16_t *)(b + 0x62) = (uint16_t)(nil * 2 + 2);
        *(uint64_t *)(b + 0x68) = at + ncl * 2 + 2;
        ncmd[ncl] = 0, nimg[nil] = 0;
    }
    static unsigned seq;
    snprintf(path, n, "/tmp/not-params-%d-%u", (int)getpid(), ++seq);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    static const uint8_t zero[8];
    int bad = fd < 0 || write(fd, b, len) != (ssize_t)len || write(fd, zero, eoff - len) != (ssize_t)(eoff - len) ||
              (elen && write(fd, er->data + (ea - er->base), elen) != (ssize_t)elen) ||
              (ncl && (write(fd, ncmd, ncl * 2 + 2) != (ssize_t)(ncl * 2 + 2) ||
                       write(fd, nimg, nil * 2 + 2) != (ssize_t)(nil * 2 + 2)));
    if (fd >= 0)
        close(fd);
    free(b);
    if (bad) {
        unlink(path);
        return STATUS_NO_MEMORY;
    }
    return 0;
}

/* what it was given beyond its parameters and environment (0237: a sandbox's VirtualAllocEx and its writes, and
   what it wrote over its image and ntdll): a file peload puts in before the program runs. "NOTMEM1", then each
   (oldest first): base, size (8 bytes each), PAGE_* protection, kind (4 each: 1 a region, 2 a patch), its bytes.
   Regions never written are left out, and the parameters' and environment's (in the parameters' file) */
static uint32_t mem_file(struct nproc *p, char *path, size_t n)
{
    uint64_t pa = 0, ea = 0;
    if (!(p->wow ? mem_read(p, PEB32_AT + 0x10, &pa, 4) : mem_read(p, PEB_AT + 0x20, &pa, 8)) && pa)
        mem_read(p, pa + (p->wow ? 0x48 : 0x80), &ea, p->wow ? 4 : 8);
    struct rgn *v[512];
    int k = 0;
    for (struct rgn *r = p->mem; r && k < 512; r = r->next)
        if (r->data && r->base != PEB_AT && (r->patch || !((pa && pa - r->base < r->size) || (ea && ea - r->base < r->size))))
            v[k++] = r;
    path[0] = 0;
    if (!k)
        return 0;
    static unsigned seq;
    snprintf(path, n, "/tmp/not-mem-%d-%u", (int)getpid(), ++seq);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int bad = fd < 0 || write(fd, "NOTMEM1", 8) != 8;
    while (!bad && k-- > 0) {
        struct rgn *r = v[k];
        uint64_t h[2] = { r->base, r->size };
        uint32_t w[2] = { r->prot, r->patch ? 2u : 1u };
        bad = write(fd, h, 16) != 16 || write(fd, w, 8) != 8 || write(fd, r->data, r->size) != (ssize_t)r->size;
    }
    if (fd >= 0)
        close(fd);
    if (bad) {
        unlink(path);
        path[0] = 0;
        return STATUS_NO_MEMORY;
    }
    if (verbose)
        fprintf(stderr, "not: process %d given its memory (%s)\n", p->pid, path);
    return 0;
}

/* NtResumeThread on a waiting process's first thread: it starts (1: answered) */
int proc_resume(struct call *c)
{
    struct handle *th = handle_get(c->q.pid, arg(c, 0), H_THREAD);
    struct nproc *p = th ? rec_of(th) : 0;
    if (!p)
        return 0;
    uint32_t prev = p->state == PR_PENDING ? 1 : 0;
    if (p->state == PR_PENDING) {
        struct go g;
        memset(&g, 0, sizeof g);
        uint32_t st = params_file(p, g.params, sizeof g.params);
        if (!st && (st = mem_file(p, g.mem, sizeof g.mem)))
            unlink(g.params);
        if (st) {
            done(c, st);
            return 1;
        }
        for (int i = 0; i < 3; i++)     /* its standard descriptors: its parent's */
            g.f[g.n].pid = p->parent, g.f[g.n].fd = i, g.f[g.n].to = i, g.n++;
        handles_take_fds(p->pid, g.f, &g.n, NGO);   /* (its handles' files: the processes' they came from) */
        if (write(p->go, &g, sizeof g) != (ssize_t)sizeof g) {
            unlink(g.params);
            if (g.mem[0])
                unlink(g.mem);
            done(c, STATUS_NO_MEMORY);
            return 1;
        }
        close(p->go);
        p->go = -1;
        p->state = PR_RUNNING;
        while (p->mem) {                /* (what it was given: its own now) */
            struct rgn *r = p->mem;
            p->mem = r->next;
            free(r->data);
            free(r);
        }
        if (verbose)
            fprintf(stderr, "not: process %d started\n", p->pid);
    }
    done(c, arg(c, 1) && poke(c->q.pid, arg(c, 1), &prev, 4) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
    return 1;
}

/* ---- NtQueryInformationProcess, NtTerminateProcess on another one (1: answered) ---- */
int proc_query(struct call *c)
{
    struct nproc *p = proc_of(c, arg(c, 0));
    if (!p)
        return 0;
    if ((uint32_t)arg(c, 1) != 0) {     /* (ProcessBasicInformation only) */
        done(c, STATUS_INVALID_INFO_CLASS);
        return 1;
    }
    uint64_t peb = p->state == PR_PENDING ? PEB_AT : 0, teb = thread_teb(p->pid, (uint64_t)p->pid);
    if (p->state == PR_RUNNING && teb)
        peek(p->pid, teb + 0x60, &peb, 8);
    uint64_t b[6] = { p->state == PR_GONE ? p->code : STATUS_PENDING, peb, 0xFF, 8, NT_ID(p->pid), NT_ID(p->parent) };
    uint32_t len = (uint32_t)arg(c, 3), n = sizeof b;
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), &n, 4);
    done(c, len < n ? 0xC0000004u : poke(c->q.pid, arg(c, 2), b, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
    return 1;
}

/* a thread handle's of another process (its main thread): ThreadBasicInformation (1: answered) */
int proc_query_thread(struct call *c)
{
    struct handle *th = arg(c, 0) == (uint64_t)-2 ? 0 : handle_get(c->q.pid, arg(c, 0), H_THREAD);
    struct nproc *p = th ? rec_of(th) : 0;
    if (!p)
        return 0;
    if ((uint32_t)arg(c, 1) != 0) {
        done(c, STATUS_INVALID_INFO_CLASS);
        return 1;
    }
    uint64_t b[6] = { p->state == PR_GONE ? p->code : STATUS_PENDING, 0, NT_ID(p->pid), NT_ID(p->pid), 0xFF, 8 };
    uint32_t len = (uint32_t)arg(c, 3), n = 0x30;
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), &n, 4);
    done(c, len < n ? 0xC0000004u : poke(c->q.pid, arg(c, 2), b, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
    return 1;
}

/* a process handle's Linux pid, for one NOT made that has not ended (0: none) */
int proc_pid_of(int pid, uint64_t h)
{
    struct nproc *p = rec_of(handle_get(pid, h, H_PROCESS));
    return p && p->state != PR_GONE ? p->pid : 0;
}

/* a process NOT made ended by NOT (a job's KILL_ON_JOB_CLOSE): as NtTerminateProcess of it */
void proc_kill_pid(int lpid, uint32_t code)
{
    for (struct nproc *p = procs; p; p = p->next)
        if (p->pid == lpid && p->state != PR_GONE) {
            p->code = code, p->coded = 1;
            kill(p->pid, SIGKILL);
            if (p->state == PR_PENDING) {
                waitpid(p->pid, 0, 0);
                process_gone(p->pid);
                ended(p, p->code);
            }
            return;
        }
}

int proc_terminate(struct call *c)
{
    struct nproc *p = proc_of(c, arg(c, 0));
    if (!p)
        return 0;
    if (p->state != PR_GONE) {
        p->code = (uint32_t)arg(c, 1), p->coded = 1;
        kill(p->pid, SIGKILL);
        if (p->state == PR_PENDING) {
            waitpid(p->pid, 0, 0);
            process_gone(p->pid);
            ended(p, p->code);
        }                               /* (a running one: gone as procs_tick reaps it) */
    }
    done(c, STATUS_SUCCESS);
    return 1;
}
