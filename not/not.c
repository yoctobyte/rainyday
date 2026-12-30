/* NOT (nilOT: OT, "old technology", is our name for the NT interface): the userland server of NT processes (ticket 0084). The
   kernel (RULSW, ticket 0083) forwards each NT system call of an NT
   process here over /dev/rulsw; NOT answers with the NT status, or has
   the calling thread run a Linux call in its own context (delegation:
   NtWriteFile becomes write() on the client's own buffer, so the data
   never passes through here), as often as a call needs, each result
   going to the handler's continuation. The messages:
   include/uapi/rainyday/rulsw.h. This file: the loop, the call table,
   delegation, the client's memory, handles.

     not [-v]          (root: /dev/rulsw is CAP_SYS_ADMIN's) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <execinfo.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <sys/wait.h>
#include "not.h"
#include "w32k.h"
void gdi_batch_flush(struct call *c);
void display_flush(void);
int display_fd(void);
void display_input(void);
#include "kusd.h"
#include "ntnames.h"

int verbose;
static int dev;

/* ---- the client's memory ---- */

/* a process's memory, by its pid; its first thread gone (a Windows main thread may end before the others:
   lsass's), by one of its threads still running, as Linux and Rainyday take only a live thread's id then */
int peek(int pid, uint64_t addr, void *buf, size_t n)
{
    if (!n)
        return 0;
    if (w32k32_novs && w32k32_ov_peek(pid, addr, buf, n) >= 0)
        return 0;                       /* (a 32-bit program's call's structures as x64's: nt_w32k32.c) */
    struct iovec l = { buf, n }, r = { (void *)addr, n };
    ssize_t k = process_vm_readv(pid, &l, 1, &r, 1, 0);
    int t;
    if (k < 0 && errno == ESRCH && (t = thread_live_tid(pid)))
        k = process_vm_readv(t, &l, 1, &r, 1, 0);
    return k == (ssize_t)n ? 0 : -1;
}

int poke(int pid, uint64_t addr, const void *buf, size_t n)
{
    if (!n)
        return 0;
    if (w32k32_novs && w32k32_ov_poke(pid, addr, buf, n) >= 0)
        return 0;
    static uint64_t watch = 1;          /* (NOT_WATCH=hex: every write of ours over that address, said) */
    if (watch == 1)
        watch = getenv("NOT_WATCH") ? strtoull(getenv("NOT_WATCH"), 0, 16) : 0;
    if (watch && addr <= watch + 3 && watch < addr + n) {
        uint32_t v = 0;
        size_t o = watch > addr ? watch - addr : 0;
        memcpy(&v, (const char *)buf + o, n - o < 4 ? n - o : 4);
        fprintf(stderr, "not: watch: pid %d writes %#llx+%zu (%#x at the watch), from %p (addr2line -e not)\n", pid,
                (unsigned long long)addr, n, v, __builtin_return_address(0));
    }
    struct iovec l = { (void *)buf, n }, r = { (void *)addr, n };
    ssize_t k = process_vm_writev(pid, &l, 1, &r, 1, 0);
    int t;
    if (k < 0 && errno == ESRCH && (t = thread_live_tid(pid)))
        k = process_vm_writev(t, &l, 1, &r, 1, 0);
    return k == (ssize_t)n ? 0 : -1;
}

/* the i-th argument: four in registers, the rest on the stack above the
   ntdll stub's return address and home space */
uint64_t arg(struct call *c, int i)
{
    uint64_t v = 0;
    if (i < 4)
        return c->q.arg[i];
    if (!c->sa_n)                       /* (the first: the next twelve in one read, a call's peeks being most of its cost) */
        c->sa_n = peek(c->q.pid, c->q.rsp + 0x28, c->sa, sizeof c->sa) ? -1 : 12;
    if (i - 4 < c->sa_n)
        return c->sa[i - 4];
    peek(c->q.pid, c->q.rsp + 0x28 + 8 * (uint64_t)(i - 4), &v, 8);
    return v;
}

uint32_t out(struct call *c, uint64_t addr, uint64_t room, const void *data, uint64_t n, uint64_t retlen)
{
    if (retlen) {
        uint32_t l = (uint32_t)n;
        if (poke(c->q.pid, retlen, &l, 4))
            return STATUS_ACCESS_VIOLATION;
    }
    if (room < n)
        return STATUS_INFO_LENGTH_MISMATCH;
    return poke(c->q.pid, addr, data, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS;
}

uint64_t peb_of(struct call *c)
{
    uint64_t peb = 0;
    if (c->q.teb)
        peek(c->q.pid, c->q.teb + 0x60, &peb, 8);
    return peb;
}

/* a place in the client for what a delegated call reads: the thread's pages after its TEB (slots 0, 1), else
   below its stack pointer (where its stack may not be committed yet) */
uint64_t scratch(struct call *c, int slot, const void *data, size_t n)
{
    if (c->q.teb && slot < 2 && n <= 0x1000 && !poke(c->q.pid, c->q.teb + 0x2000 + 0x1000 * (uint64_t)slot, data, n))
        return c->q.teb + 0x2000 + 0x1000 * (uint64_t)slot;
    uint64_t at = (c->q.rsp - 0x800 - 0x1000 * (uint64_t)(slot + 1)) & ~0xFull;
    return n > 0x1000 || poke(c->q.pid, at, data, n) ? 0 : at;
}

uint32_t from_errno(int64_t r)
{
    switch (-r) {
    case ENOENT: return STATUS_OBJECT_NAME_NOT_FOUND;
    case ENOTDIR: return STATUS_OBJECT_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return STATUS_ACCESS_DENIED;
    case EISDIR: return STATUS_FILE_IS_A_DIRECTORY;
    case ENOMEM: return STATUS_NO_MEMORY;
    case EEXIST: return STATUS_OBJECT_NAME_COLLISION;
    case EFAULT: return STATUS_ACCESS_VIOLATION;
    case EINVAL: return STATUS_INVALID_PARAMETER;
    case EBADF: return STATUS_INVALID_HANDLE;
    }
    return STATUS_IO_DEVICE_ERROR;
}

size_t utf8(uint32_t ch, char *o)
{
    if (ch < 0x80) { o[0] = (char)ch; return 1; }
    if (ch < 0x800) { o[0] = (char)(0xC0 | ch >> 6); o[1] = (char)(0x80 | (ch & 0x3F)); return 2; }
    if (ch < 0x10000) { o[0] = (char)(0xE0 | ch >> 12); o[1] = (char)(0x80 | (ch >> 6 & 0x3F));
                        o[2] = (char)(0x80 | (ch & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | ch >> 18); o[1] = (char)(0x80 | (ch >> 12 & 0x3F));
    o[2] = (char)(0x80 | (ch >> 6 & 0x3F)); o[3] = (char)(0x80 | (ch & 0x3F)); return 4;
}

uint32_t read_ustr(struct call *c, uint64_t addr, char *buf, size_t n)
{
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } us;
    if (peek(c->q.pid, addr, &us, sizeof us))
        return STATUS_ACCESS_VIOLATION;
    return read_wstr(c, us.buf, us.len, buf, n);
}

uint32_t read_wstr(struct call *c, uint64_t addr, uint32_t bytes, char *buf, size_t n)
{
    struct { uint32_t len; uint64_t buf; } us = { bytes, addr };
    uint16_t w[2048];
    if (us.len > sizeof w || (us.len && peek(c->q.pid, us.buf, w, us.len)))
        return STATUS_OBJECT_NAME_INVALID;
    size_t o = 0;
    for (unsigned i = 0; i < us.len / 2u; i++) {
        uint32_t ch = w[i];
        if (ch >= 0xD800 && ch < 0xDC00 && i + 1 < us.len / 2u) {
            ch = 0x10000 + ((ch - 0xD800) << 10) + (w[i + 1] - 0xDC00u);
            i++;
        }
        if (o + 5 >= n)
            return STATUS_OBJECT_NAME_INVALID;
        o += utf8(ch, buf + o);
    }
    buf[o] = 0;
    return 0;
}

uint32_t read_oa_name(struct call *c, uint64_t oa, char *buf, size_t n)
{
    uint64_t root = 0, name = 0;
    uint32_t o32[3], us32[2];           /* (a 32-bit caller's, WoW64: Length, RootDirectory 4, ObjectName 8) */
    if (c->wow) {
        if (!oa || peek(c->q.pid, oa, o32, sizeof o32))
            return STATUS_ACCESS_VIOLATION;
        root = o32[1], name = o32[2];
    } else if (!oa || peek(c->q.pid, oa + 8, &root, 8) || peek(c->q.pid, oa + 0x10, &name, 8))
        return STATUS_ACCESS_VIOLATION;
    size_t at = 0;
    if (root) {
        struct handle *h = handle_get(c->q.pid, root, -1);
        if (!h || !h->name)
            return STATUS_INVALID_HANDLE;
        at = (size_t)snprintf(buf, n, "%s\\", h->name);
        if (at >= n)
            return STATUS_OBJECT_NAME_INVALID;
    }
    if (name && c->wow)                 /* (its UNICODE_STRING: Length, MaximumLength, Buffer 4) */
        return peek(c->q.pid, name, us32, 8) || read_wstr(c, us32[1], us32[0] & 0xFFFF, buf + at, n - at)
               ? STATUS_ACCESS_VIOLATION : 0;
    return name ? read_ustr(c, name, buf + at, n - at) : (buf[at] = 0, 0);
}

/* ---- handles ---- */

#define NPROC 64
#define NHANDLE 1024
static struct client {
    int pid;
    struct handle h[NHANDLE];
    uint32_t cp_in, cp_out;                     /* its console's code pages (0: not set: 437) */
} clients[NPROC];

uint32_t *console_cp(int pid, int output);

/* the processes NOT serves (their pids, as many as fit; how many) and a process's open handles */
int client_pids(int *out, int max)
{
    int n = 0;
    for (int i = 0; i < NPROC && n < max; i++)
        if (clients[i].pid > 0)
            out[n++] = clients[i].pid;
    return n;
}

int client_handles(int pid)
{
    int n = 0;
    for (int i = 0; i < NPROC; i++)
        if (clients[i].pid == pid)
            for (int k = 0; k < NHANDLE; k++)
                n += clients[i].h[k].kind != H_FREE;
    return n;
}

static struct client *client(int pid)
{
    struct client *free_one = 0;
    for (int i = 0; i < NPROC; i++) {
        if (clients[i].pid == pid)
            return &clients[i];
        if (!clients[i].pid && !free_one)
            free_one = &clients[i];
    }
    if (!free_one)
        return 0;
    memset(free_one, 0, sizeof *free_one);
    free_one->pid = pid;
    for (int i = 0; i < 3; i++) {       /* handles 4, 8, 12: its fds 0, 1, 2 */
        free_one->h[i + 1].kind = H_FILE;
        free_one->h[i + 1].fd = i;
    }
    return free_one;
}

struct handle *handle_get(int pid, uint64_t h, int kind)
{
    struct client *cl = client(pid);
    h &= ~(uint64_t)3;                  /* (the low two bits: the caller's tags, NT ignores them: OBJ_HANDLE_TAGBITS) */
    if (!cl || h / 4 >= NHANDLE || !h)
        return 0;
    struct handle *x = &cl->h[h / 4];
    return x->kind != H_FREE && (kind < 0 || x->kind == kind) ? x : 0;
}

/* d a copy of s (another reference to the same object), into process to; s's fd, if any, is from's */
static void handle_copy(struct handle *d, const struct handle *s, int from, int to)
{
    d->kind = s->kind;
    memcpy(d->x, s->x, sizeof d->x);
    d->name = s->name ? strdup(s->name) : 0;
    d->path = s->path ? strdup(s->path) : 0;
    d->o = obj_get(s->o);
    d->access = s->access;
    d->inherit = s->inherit;
    d->fd = -1, d->fd_pid = 0;
    if (s->fd >= 0 && from != to)
        d->fd = s->fd, d->fd_pid = s->fd_pid ? s->fd_pid : from;
    if (d->kind == H_PIPE)
        pipe_handle_dup(d);
    if (d->kind == H_PORT)
        port_handle_dup(d);
    if (d->kind == H_IOCP)
        iocp_handle_dup(d);
    if (d->kind == H_AFD)
        afd_handle_dup(d);
    if (d->kind == H_JOB)
        job_handle_dup(d);
    if (d->kind == H_PROCESS || d->kind == H_THREAD)
        proc_handle_dup(d);
}

/* CreateProcess's bInheritHandles: from's inheritable handles into to (not started yet), at the same values
   (what was there: its own standard ones, dropped); its threads' handles not (they name from's threads) */
void handles_inherit(int from, int to)
{
    struct client *f = client(from), *t = client(to);
    for (int i = 1; f && t && i < NHANDLE; i++) {
        struct handle *s = &f->h[i];
        if (s->kind == H_FREE || !s->inherit || (s->kind == H_THREAD && !s->x[2]))
            continue;
        if (t->h[i].kind != H_FREE)
            handle_free(to, (uint64_t)i * 4);
        handle_copy(&t->h[i], s, from, to);
    }
}

/* NtSetInformationObject(handle, ObjectHandleFlagInformation 4, {Inherit, ProtectFromClose}, 2) */
void nt_set_information_object(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), -1);
    uint8_t f[2] = { 0, 0 };
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if ((uint32_t)arg(c, 1) != 4) {
        done(c, STATUS_INVALID_INFO_CLASS);
        return;
    }
    if ((uint32_t)arg(c, 3) < 2 || peek(c->q.pid, arg(c, 2), f, 2)) {
        done(c, (uint32_t)arg(c, 3) < 2 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
        return;
    }
    h->inherit = f[0] != 0;
    done(c, STATUS_SUCCESS);
}

/* a process's handles whose fds are another's (duplicated into it before it started): the moves told (from
   that process's fd to the next of its own, from 3), the handles renumbered */
void handles_take_fds(int pid, struct fdmove *f, int *n, int max)
{
    struct client *cl = client(pid);
    int to = 3;
    for (int i = 0; cl && i < NHANDLE && *n < max; i++) {
        struct handle *x = &cl->h[i];
        if (x->kind == H_FREE || x->fd < 0 || !x->fd_pid)
            continue;
        f[*n].pid = x->fd_pid, f[*n].fd = x->fd, f[*n].to = to;
        (*n)++;
        x->fd = to++, x->fd_pid = 0;
        if (x->kind == H_SECTION)
            x->x[3] = (uint64_t)x->fd;
    }
}

static struct call *serving;            /* the call being served (its handler, its delegated calls' results) */
int serving_pid(void) { return serving ? serving->q.pid : 0; }

uint64_t handle_new(int pid, int kind, struct handle **out_h)
{
    struct client *cl = client(pid);
    for (int i = 8; cl && i < NHANDLE; i++)
        if (cl->h[i].kind == H_FREE) {
            memset(&cl->h[i], 0, sizeof cl->h[i]);
            cl->h[i].kind = kind;
            cl->h[i].fd = -1;
            cl->h[i].inherit = serving && serving->q.pid == pid && serving->inherit;
            *out_h = &cl->h[i];
            return (uint64_t)i * 4;
        }
    return 0;
}

void handle_free(int pid, uint64_t h)
{
    struct handle *x = handle_get(pid, h, -1);
    if (x) {
        if (x->kind == H_PIPE)
            pipe_handle_close(x);
        if (x->kind == H_PORT)
            port_handle_close(x);
        if (x->kind == H_IOCP)
            iocp_handle_close(x);
        if (x->kind == H_AFD)
            afd_handle_close(x);
        if (x->kind == H_JOB)
            job_handle_close(x);
        if (x->kind == H_PROCESS || x->kind == H_THREAD)
            proc_handle_close(x);
        if (x->kind == H_FILE) {
            file_locks_drop(pid, h);
            dirwatch_drop(pid, h);
        }
        if (x->kind == H_PIPE)
            dirwatch_drop(pid, h);      /* (its completion port's binding, kept there) */
        free(x->name);
        free(x->path);
        obj_put(x->o);
        memset(x, 0, sizeof *x);
    }
}

uint32_t *console_cp(int pid, int output)
{
    struct client *cl = client(pid);
    if (!cl)
        return 0;
    uint32_t *cp = output ? &cl->cp_out : &cl->cp_in;
    if (!*cp)
        *cp = 437;                      /* (OEM's, as Windows: programs rely on it; NOT renders it as
                                           UTF-8 on a terminal, nt_file.c) */
    return cp;
}

int process_alive(int pid)
{
    for (int i = 0; i < NPROC; i++)
        if (clients[i].pid == pid)
            return 1;
    return 0;
}

static void duplicated_fd(struct call *c, int64_t r)
{
    int pid = c->q.pid;
    struct handle *h = handle_get(pid, c->v[5], -1);
    if (r < 0 && r > -4096) {
        if (h)
            handle_free(pid, c->v[5]);
        done(c, from_errno(r));
        return;
    }
    if (h) {
        h->fd = (int)r;
        if (h->kind == H_SECTION && h->x[3] == c->v[6])
            h->x[3] = (uint64_t)r;      /* (a data section's views map its own fd) */
    }
    if (((uint32_t)arg(c, 6) & 1) && arg(c, 1) != (uint64_t)-2)
        handle_free(pid, arg(c, 1));
    done(c, poke(pid, arg(c, 3), &c->v[5], 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtDuplicateObject(source process, source, target process, target*, access, attributes, options):
   from this process, into it or one it made (a file's fd: into one not started yet); objects, threads (this
   one too: -2), directories, keyed events, processes, keys (its path: crypt32's registry stores) */
void nt_duplicate_object(struct call *c)
{
    uint64_t src = arg(c, 1);
    uint32_t opts = (uint32_t)arg(c, 6);
    int pid = c->q.pid, tpid = arg(c, 3) ? proc_handle_pid(pid, arg(c, 2)) : pid;
    if (arg(c, 0) != (uint64_t)-1) {
        fprintf(stderr, "not: NtDuplicateObject from another process: not implemented\n");
        done(c, STATUS_NOT_IMPLEMENTED);
        return;
    }
    if (!tpid) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    struct handle tmp = { .kind = H_THREAD, .fd = -1, .x = { (uint64_t)c->q.tid } }, *s = &tmp, *h;
    struct handle *self = 0;
    uint64_t selfv = 0;
    if (src == (uint64_t)-1) {          /* (its own process, the pseudo-handle: a real handle made, then duplicated as
                                           any, and let go) */
        if (!(selfv = proc_self_handle(pid, 0x1fffff, &self))) {
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        src = selfv, opts |= 1;         /* (DUPLICATE_CLOSE_SOURCE: the made one goes) */
    }
    if (src != (uint64_t)-2 && !(s = handle_get(pid, src, -1))) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    int fdk = s->kind == H_FILE || s->kind == H_SECTION;   /* (files, sections: an fd of the client's, if any) */
    if ((s->fd >= 0 && !fdk) ||
        (!fdk && s->kind != H_THREAD && s->kind != H_DIR && s->kind != H_KEYED && s->kind != H_PIPE &&
         s->kind != H_PROCESS && s->kind != H_IOCP && s->kind != H_TOKEN && s->kind != H_AFD && s->kind != H_KEY && !s->o) ||
        (tpid != pid && ((s->kind == H_THREAD && !s->x[2]) ||
                         (s->fd >= 0 && !proc_is_pending(tpid) && !(s->kind == H_SECTION && s->x[5]))))) {
        fprintf(stderr, "not: NtDuplicateObject of a handle of kind %d: not implemented\n", s->kind);
        done(c, STATUS_NOT_IMPLEMENTED);
        return;
    }
    if (!arg(c, 3)) {                   /* (only closing the source) */
        if (opts & 1)
            handle_free(pid, src);
        done(c, STATUS_SUCCESS);
        return;
    }
    uint64_t hv = handle_new(tpid, s->kind, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    memcpy(h->x, s->x, sizeof h->x);
    h->inherit = (opts & 4) /* DUPLICATE_SAME_ATTRIBUTES */ ? s->inherit : ((uint32_t)arg(c, 5) & 2) != 0;
    h->name = s->name ? strdup(s->name) : 0;
    h->o = obj_get(s->o);
    h->access = s->access;
    h->path = s->path ? strdup(s->path) : 0;
    h->fd = -1;
    if (h->kind == H_PIPE)
        pipe_handle_dup(h);
    if (h->kind == H_PORT)
        port_handle_dup(h);
    if (h->kind == H_IOCP)
        iocp_handle_dup(h);
    if (h->kind == H_AFD)
        afd_handle_dup(h);
    if (h->kind == H_JOB)
        job_handle_dup(h);
    if (h->kind == H_PROCESS || h->kind == H_THREAD)
        proc_handle_dup(h);
    if (s->fd >= 0 && tpid != pid && s->kind == H_SECTION && s->x[5] && !proc_is_pending(tpid)) {
        h->x[3] = (uint64_t)-1, h->x[5] = 0;   /* (a pagefile section into a running process: its views there anonymous,
                                                  as before memfds; passing the fd across: later) */
    } else if (s->fd >= 0 && tpid != pid) {    /* (into a process not started: its fd taken as it starts) */
        h->fd = s->fd, h->fd_pid = s->fd_pid ? s->fd_pid : pid;
    } else if (s->fd >= 0) {            /* (the fd duplicated in the process: the same open file, as NT's object) */
        c->v[5] = hv, c->v[6] = (uint64_t)s->fd;
        delegate(c, duplicated_fd, L_dup, (uint64_t)s->fd, 0, 0, 0, 0, 0);
        return;
    }
    if ((opts & 1) && src != (uint64_t)-2)      /* DUPLICATE_CLOSE_SOURCE */
        handle_free(pid, src);
    done(c, poke(pid, arg(c, 3), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void process_gone(int pid)
{
    threads_gone(pid);
    pipes_process_gone(pid);
    afds_process_gone(pid);
    con_process_gone(pid);
    token_process_gone(pid);
    procs_process_gone(pid);
    file_locks_process_gone(pid);
    dirwatch_drop(pid, ~0ull);
    views_process_gone(pid);
    struct client *cl = client(pid);
    if (!cl)
        return;
    for (int i = 0; i < NHANDLE; i++) {
        if (cl->h[i].kind == H_PIPE)
            pipe_handle_close(&cl->h[i]);
        if (cl->h[i].kind == H_PORT)
            port_handle_close(&cl->h[i]);
        if (cl->h[i].kind == H_IOCP)
            iocp_handle_close(&cl->h[i]);
        if (cl->h[i].kind == H_AFD)
            afd_handle_close(&cl->h[i]);
        if (cl->h[i].kind == H_JOB)
            job_handle_close(&cl->h[i]);
        if (cl->h[i].kind == H_PROCESS || cl->h[i].kind == H_THREAD)
            proc_handle_close(&cl->h[i]);
        free(cl->h[i].name);
        free(cl->h[i].path);
        obj_put(cl->h[i].o);
    }
    memset(cl, 0, sizeof *cl);
    waits_wake(0);                      /* (its mutants: abandoned) */
    w32k_gone(pid);
}

/* ---- calls and delegation ---- */

#define NCALL 256
static struct call *calls[NCALL];       /* waiting for a delegated call's result */

static uint64_t mono_ns(int clock);
static void live_del(uint64_t tag);

static const char *call_name(uint64_t nr)
{
    if (nr >= 0x1000 && nr - 0x1000 < W32K_NCALLS)
        return w32k_calls[nr - 0x1000].name;  /* (win32k's: from 0x1000) */
    return nr < NT_NCALLS ? nt_calls[nr].name : "(beyond the table)";
}

const char *nt_call_name(uint64_t nr)  /* (not.h's: by number, win32k's from 0x1000) */
{
    return call_name(nr);
}

/* NOT_PROF=1: each call's time in NOT by number: finding its handler, running it, the display flush after; and
   the replies' (gdi_dibs_push and the write). The program dumps it with OutputDebugString("not-prof-dump") and
   starts again with "not-prof-reset" (0: off, one test per call) */
static int prof_on = -1;
static struct prof { uint64_t n, find, run, flush; } prof[NT_NCALLS + W32K_NCALLS];
static uint64_t prof_done_n, prof_done_ns;

static int prof_enabled(void)
{
    if (prof_on < 0)
        prof_on = getenv("NOT_PROF") && *getenv("NOT_PROF") == '1';
    return prof_on;
}

static struct prof *prof_of(uint64_t nr)
{
    if (nr >= 0x1000 && nr - 0x1000 < W32K_NCALLS)
        return &prof[NT_NCALLS + (nr - 0x1000)];
    return nr < NT_NCALLS ? &prof[nr] : 0;
}

static void prof_dump(void)
{
    int idx[NT_NCALLS + W32K_NCALLS], k = 0;
    uint64_t all = 0;
    for (int i = 0; i < NT_NCALLS + W32K_NCALLS; i++)
        if (prof[i].n) {
            idx[k++] = i;
            all += prof[i].find + prof[i].run + prof[i].flush;
        }
    for (int a = 1; a < k; a++)         /* (by time, the costliest first) */
        for (int b = a; b > 0; b--) {
            struct prof *x = &prof[idx[b - 1]], *y = &prof[idx[b]];
            if (x->find + x->run + x->flush >= y->find + y->run + y->flush)
                break;
            int t = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = t;
        }
    fprintf(stderr, "not: prof: %llu us in calls, %llu us in %llu replies\n", (unsigned long long)(all / 1000),
            (unsigned long long)(prof_done_ns / 1000), (unsigned long long)prof_done_n);
    for (int a = 0; a < k && a < 40; a++) {
        int i = idx[a];
        struct prof *x = &prof[i];
        const char *name = i < NT_NCALLS ? nt_calls[i].name : w32k_calls[i - NT_NCALLS].name;
        uint64_t t = x->find + x->run + x->flush;
        fprintf(stderr, "not: prof %-34s %8llu calls %9llu us %7.2f us each: find %.2f run %.2f flush %.2f\n", name,
                (unsigned long long)x->n, (unsigned long long)(t / 1000), t / 1000.0 / (double)x->n,
                x->find / 1000.0 / (double)x->n, x->run / 1000.0 / (double)x->n, x->flush / 1000.0 / (double)x->n);
    }
}

void done(struct call *c, uint32_t status)
{
    done_value(c, status);
}

/* a 32-bit program's win32k call ends (done_value, or callback_finish's answer after a callback): its structures'
   x64 copies back to its own, its GDI attributes and what it changed in its i386 area (user32 reads it without
   asking: UpdateWindow's hrgnUpdate) */
void wow_call_end(struct call *c)
{
    if ((w32k32_novs && w32k32_args_out(c)) || c->wow) {
        if (c->wow) {
            extern uint64_t w32k32_prof_gdi;
            uint64_t w32k32_ns(void), t0 = w32k32_ns();
            gdi_wow_out(c->q.pid);
            w32k32_prof_gdi += w32k32_ns() - t0;
        }
        w32k32_mirror();
    }
}

void done_value(struct call *c, uint64_t value)
{
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_DONE, .tag = c->q.tag, .status = value };
    wow_call_end(c);
    if (!c->q.tag && !c->q.pid) {       /* (a request of NOT's own, thread_inject's: no client to answer) */
        free(c);
        return;
    }
    if (verbose && value)
        fprintf(stderr, "not:   -> %#llx\n", (unsigned long long)value);
    else if (c->traced && traced("result")) { /* (NOT_TRACE=...,result: the traced calls' answers, a wait's when it
                                                 ends; a handle made, the handle) */
        const char *nm = call_name(c->q.nr);
        uint64_t h = 0;
        if (!value && c->q.nr < 0x1000 && (!strncmp(nm, "NtCreate", 8) || !strncmp(nm, "NtOpen", 6)))
            peek(c->q.pid, c->q.arg[0], &h, 8);
        fprintf(stderr, h ? "not: %d/%d %s -> %#llx, handle %#llx\n" : "not: %d/%d %s -> %#llx\n", c->q.pid, c->q.tid,
                nm, (unsigned long long)value, (unsigned long long)h);
    }
    uint64_t pt0 = prof_on > 0 ? mono_ns(CLOCK_MONOTONIC) : 0;
    gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "not: reply to %llx: %s\n", (unsigned long long)c->q.tag, strerror(errno));
    if (pt0) {
        prof_done_n++;
        prof_done_ns += mono_ns(CLOCK_MONOTONIC) - pt0;
    }
    live_del(c->q.tag);
    for (int i = 0; i < NCALL; i++)
        if (calls[i] == c)
            calls[i] = 0;
    free(c);
}

/* a WoW64 process's call (0200): its TEB's WowTebOffset (0x180C) set, as peload and nt_thread.c make it */
int wow_process(struct call *c)
{
    int32_t off = 0;
    return c->wow || (c->q.teb && !peek(c->q.pid, c->q.teb + 0x180C, &off, 4) && off);
}

/* a gap of n bytes (64 KiB aligned) in pid's address space within [lo, hi), from below; 0 none */
static uint64_t wow_gap(int pid, uint64_t n, uint64_t lo, uint64_t hi)
{
    char path[64], line[512];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    uint64_t at = lo, found = 0;
    n = (n + 0xFFFF) & ~0xFFFFull;
    while (!found && fgets(line, sizeof line, f)) {
        unsigned long long s, e;
        if (sscanf(line, "%llx-%llx", &s, &e) != 2)
            continue;
        if (s >= at + n && at + n <= hi)
            found = at;
        else if (e > at)
            at = (e + 0xFFFF) & ~0xFFFFull;
        if (at >= hi)
            break;
    }
    fclose(f);
    if (!found && at + n <= hi)
        found = at;
    return found;
}

static void wow_mmap_k(struct call *c, int64_t r)
{
    if (r == -ENOMEM && c->m32[6] < 2) {   /* (MAP_32BIT's 1..2 GiB full: below it, then 2..4 GiB) */
        uint64_t g = c->m32[6]++ == 0 ? wow_gap(c->q.pid, c->m32[1], 0x10000000, 0x40000000)
                                      : wow_gap(c->q.pid, c->m32[1], 0x80000000ull, 0xFFFE0000ull);
        if (!g && c->m32[6] == 1)
            g = wow_gap(c->q.pid, c->m32[1], 0x80000000ull, 0xFFFE0000ull), c->m32[6] = 2;
        if (g) {
            if (verbose)
                fprintf(stderr, "not:   WoW64 mmap of %#llx: MAP_32BIT's range full, at %#llx\n",
                        (unsigned long long)c->m32[1], (unsigned long long)g);
            delegate(c, wow_mmap_k, L_mmap, g, c->m32[1], c->m32[2], (c->m32[3] & ~(uint64_t)MAP_32BIT) |
                     MAP_FIXED_NOREPLACE, c->m32[4], c->m32[5]);
            return;
        }
    }
    void (*k)(struct call *, int64_t) = c->k32;
    c->k32 = 0;
    k(c, r);
}

void delegate(struct call *c, void (*k)(struct call *, int64_t), uint64_t nr,
              uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    int slot = -1;
    if (!k) {                           /* no result comes back (exit_group): sent, and forgotten */
        struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_LINUX, .tag = c->q.tag, .nr = nr,
                               .a = { a0, a1, a2, a3, a4, a5 } };
        gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
            fprintf(stderr, "not: delegate to %llx: %s\n", (unsigned long long)c->q.tag, strerror(errno));
        live_del(c->q.tag);
        for (int i = 0; i < NCALL; i++)
            if (calls[i] == c)
                calls[i] = 0;
        free(c);
        return;
    }
    for (int i = 0; i < NCALL; i++)
        if (calls[i] == c || (!calls[i] && slot < 0))
            slot = i;
    if (slot < 0) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    calls[slot] = c;
    c->k = k;
    if (nr == L_mmap && !a0 && !(a3 & (MAP_FIXED | MAP_FIXED_NOREPLACE)) && k != wow_mmap_k && wow_process(c)) {
        a3 |= MAP_32BIT;                /* (a WoW64 process's: 32-bit code reaches only its low 4 GiB, 0200) */
        c->k32 = k, c->k = k = wow_mmap_k;
        c->m32[0] = a0, c->m32[1] = a1, c->m32[2] = a2, c->m32[3] = a3, c->m32[4] = a4, c->m32[5] = a5, c->m32[6] = 0;
    }
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_LINUX, .tag = c->q.tag, .nr = nr,
                           .a = { a0, a1, a2, a3, a4, a5 } };
    gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "not: delegate to %llx: %s\n", (unsigned long long)c->q.tag, strerror(errno));
}

/* the other answers: RULSW_CONTINUE (ctx), RULSW_GETCTX (addr, then k), RULSW_THREAD (ctx, gs, then k) */
void cont(struct call *c, uint64_t ctx)
{
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_CONTINUE, .tag = c->q.tag, .a = { ctx } };
    gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "not: continue %llx: %s\n", (unsigned long long)c->q.tag, strerror(errno));
    for (int i = 0; i < NCALL; i++)
        if (calls[i] == c)
            calls[i] = 0;
    free(c);
}

static void ask(struct call *c, void (*k)(struct call *, int64_t), uint32_t kind, uint64_t a0, uint64_t a1)
{
    int slot = -1;
    for (int i = 0; i < NCALL; i++)
        if (calls[i] == c || (!calls[i] && slot < 0))
            slot = i;
    if (slot < 0) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    calls[slot] = c;
    c->k = k;
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = kind, .tag = c->q.tag, .a = { a0, a1 } };
    gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "not: ask %llx: %s\n", (unsigned long long)c->q.tag, strerror(errno));
}

void get_context(struct call *c, uint64_t at, void (*k)(struct call *, int64_t)) { ask(c, k, RULSW_GETCTX, at, 0); }
void set_context(struct call *c, uint64_t at, void (*k)(struct call *, int64_t)) { ask(c, k, RULSW_SETCTX, at, 0); }

void unask(struct call *c)
{
    for (int i = 0; i < NCALL; i++)
        if (calls[i] == c)
            calls[i] = 0;
}

void interrupt(int tid)
{
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_INTERRUPT, .tag = (uint64_t)tid };
    gdi_dibs_push();                    /* (DIB sections drawn into: the client sees them before it goes on) */
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "not: interrupt %d: %s\n", tid, strerror(errno));
}
void start_thread(struct call *c, uint64_t ctx, uint64_t gs, void (*k)(struct call *, int64_t))
{
    ask(c, k, RULSW_THREAD, ctx, gs);
}

static struct call *call_of(uint64_t tag)
{
    for (int i = 0; i < NCALL; i++)
        if (calls[i] && calls[i]->q.tag == tag)
            return calls[i];
    return 0;
}

static const struct { const char *name; handler *h; } table[] = {
    { "NtQueryInformationProcess", nt_query_information_process },
    { "NtSetInformationProcess", nt_set_information_process },
    { "NtIsProcessInJob", nt_is_process_in_job },
    { "NtQuerySystemInformation", nt_query_system_information },
    { "NtQueryInformationThread", nt_query_information_thread },
    { "NtSetInformationThread", nt_set_information_thread },
    { "NtTerminateProcess", nt_terminate_process },
    { "NtTestAlert", nt_test_alert },
    { "NtAlertThread", nt_alert_thread },
    { "NtQueryPerformanceCounter", nt_query_performance_counter },
    { "NtQuerySystemTime", nt_query_system_time },
    { "NtOpenSymbolicLinkObject", nt_open_symbolic_link_object },
    { "NtGdiInit", nt_gdi_init },
    { "NtCallbackReturn", nt_callback_return },
    { "NtUserCallOneParam", nt_user_call_one_param },
    { "NtUserRegisterClassExWOW", nt_user_register_class_ex_wow },
    { "NtUserGetClassInfo", nt_user_get_class_info },
    { "NtUserFindExistingCursorIcon", nt_user_find_existing_cursor_icon },
    { "NtUserCreateWindowEx", nt_user_create_window_ex },
    { "NtUserDefSetText", nt_user_def_set_text },
    { "NtUserTranslateMessage", nt_user_translate_message },
    { "NtUserGetKeyState", nt_user_get_key_state },
    { "NtUserTrackMouseEvent", nt_user_track_mouse_event },
    { "NtUserGetComboBoxInfo", nt_user_get_combo_box_info },
    { "NtUserGetAsyncKeyState", nt_user_get_async_key_state },
    { "NtUserGetKeyboardState", nt_user_get_keyboard_state },
    { "NtUserSetKeyboardState", nt_user_set_keyboard_state },
    { "NtUserSetCapture", nt_user_set_capture },
    { "NtUserSetFocus", nt_user_set_focus },
    { "NtUserCallNoParam", nt_user_call_no_param },
    { "NtUserDestroyWindow", nt_user_destroy_window },
    { "NtUserSetWindowLongPtr", nt_user_set_window_long_ptr },
    { "NtUserSetWindowLong", nt_user_set_window_long },
    { "NtUserPostMessage", nt_user_post_message },
    { "NtUserGetGuiResources", nt_user_get_gui_resources },
    { "NtLockFile", nt_lock_file },
    { "NtUnlockFile", nt_unlock_file },
    { "NtUserMapVirtualKeyEx", nt_user_map_virtual_key_ex },
    { "NtUserToUnicodeEx", nt_user_to_unicode_ex },
    { "NtUserVkKeyScanEx", nt_user_vk_key_scan_ex },
    { "NtUserActivateKeyboardLayout", nt_user_activate_keyboard_layout },
    { "NtUserGetKeyboardLayoutList", nt_user_get_keyboard_layout_list },
    { "NtUserGetKeyboardLayoutName", nt_user_get_keyboard_layout_name },
    { "NtUserSetClassLong", nt_user_set_class_long },
    { "NtUserSetClassLongPtr", nt_user_set_class_long_ptr },
    { "NtUserSetWindowFNID", nt_user_set_window_fnid },
    { "NtUserCallHwnd", nt_user_call_hwnd },
    { "NtUserOpenClipboard", nt_user_open_clipboard },
    { "NtUserCloseClipboard", nt_user_close_clipboard },
    { "NtUserEmptyClipboard", nt_user_empty_clipboard },
    { "NtUserSetClipboardData", nt_user_set_clipboard_data },
    { "NtUserGetClipboardData", nt_user_get_clipboard_data },
    { "NtUserCountClipboardFormats", nt_user_count_clipboard_formats },
    { "NtUserIsClipboardFormatAvailable", nt_user_is_clipboard_format_available },
    { "NtUserGetClipboardSequenceNumber", nt_user_get_clipboard_sequence_number },
    { "NtUserGetClipboardOwner", nt_user_get_clipboard_owner },
    { "NtUserGetOpenClipboardWindow", nt_user_get_open_clipboard_window },
    { "NtUserGetClipboardViewer", nt_user_get_clipboard_viewer },
    { "NtUserGetPriorityClipboardFormat", nt_user_get_priority_clipboard_format },
    { "NtUserSetClipboardViewer", nt_user_set_clipboard_viewer },
    { "NtUserChangeClipboardChain", nt_user_change_clipboard_chain },
    { "NtUserConvertMemHandle", nt_user_convert_mem_handle },
    { "NtUserCreateLocalMemHandle", nt_user_create_local_mem_handle },
    { "NtUserGetClipboardFormatName", nt_user_get_clipboard_format_name },
    { "NtUserEnumDisplaySettings", nt_user_enum_display_settings },
    { "NtUserChangeDisplaySettings", nt_user_change_display_settings },
    { "NtUserQueryWindow", nt_user_query_window },
    { "NtUserFindWindowEx", nt_user_find_window_ex },
    { "NtUserPostThreadMessage", nt_user_post_thread_message },
    { "NtUserPeekMessage", nt_user_peek_message },
    { "NtUserGetMessage", nt_user_get_message },
    { "NtUserWaitMessage", nt_user_wait_message },
    { "NtUserWaitForInputIdle", nt_user_wait_for_input_idle },
    { "NtUserSetLayeredWindowAttributes", nt_user_set_layered_window_attributes },
    { "NtUserUpdateLayeredWindow", nt_user_update_layered_window },
    { "NtUserMessageCall", nt_user_message_call },
    { "NtUserGetThreadState", nt_user_get_thread_state },
    { "NtGdiOpenDCW", nt_gdi_open_dcw },
    { "NtGdiStartDoc", nt_gdi_start_doc },      /* (printer DCs: 0137) */
    { "NtGdiStartPage", nt_gdi_start_page },
    { "NtGdiEndPage", nt_gdi_end_page },
    { "NtGdiEndDoc", nt_gdi_end_doc },
    { "NtGdiAbortDoc", nt_gdi_abort_doc },
    { "NtGdiGetDeviceCapsAll", nt_gdi_get_device_caps_all },
    { "NtUserShowWindow", nt_user_show_window },
    { "NtUserShowWindowAsync", nt_user_show_window_async },
    { "NtUserSetWindowPos", nt_user_set_window_pos },
    { "NtUserDeferWindowPos", nt_user_defer_window_pos },
    { "NtUserEndDeferWindowPosEx", nt_user_end_defer_window_pos_ex },
    { "NtUserCallTwoParam", nt_user_call_two_param },
    { "NtUserSetTimer", nt_user_set_timer },
    { "NtUserRegisterWindowMessage", nt_user_register_window_message },
    { "NtUserCreateCaret", nt_user_create_caret },
    { "NtUserGetControlBrush", nt_user_get_control_brush },
    { "NtUserGetControlColor", nt_user_get_control_color },
    { "NtUserSetParent", nt_user_set_parent },
    { "NtUserInternalGetWindowText", nt_user_internal_get_window_text },
    { "NtGdiCreateDIBSection", nt_gdi_create_dib_section },
    { "NtUserInvalidateRgn", nt_user_invalidate_rgn },
    { "NtUserSetScrollInfo", nt_user_set_scroll_info },
    { "NtUserSBGetParms", nt_user_sb_get_parms },
    { "NtUserShowScrollBar", nt_user_show_scroll_bar },
    { "NtUserEnableScrollBar", nt_user_enable_scroll_bar },
    { "NtUserGetScrollBarInfo", nt_user_get_scroll_bar_info },
    { "NtUserMonitorFromWindow", nt_user_monitor_from_window },
    { "NtUserMonitorFromRect", nt_user_monitor_from_rect },
    { "NtUserMonitorFromPoint", nt_user_monitor_from_point },
    { "NtUserGetMonitorInfo", nt_user_get_monitor_info },
    { "NtUserGetAncestor", nt_user_get_ancestor },
    { "NtUserGetAtomName", nt_user_get_atom_name },
    { "NtUserGetClassName", nt_user_get_class_name },
    { "NtUserSetWindowsHookEx", nt_user_set_windows_hook_ex },
    { "NtUserCallNextHookEx", nt_user_call_next_hook_ex },
    { "NtUserCallMsgFilter", nt_user_call_msg_filter },
    { "NtUserDrawIconEx", nt_user_draw_icon_ex },
    { "NtGdiAlphaBlend", nt_gdi_alpha_blend },
    { "NtGdiCreateEllipticRgn", nt_gdi_create_elliptic_rgn },
    { "NtGdiCreateRoundRectRgn", nt_gdi_create_round_rect_rgn },
    { "NtGdiExtCreateRegion", nt_gdi_ext_create_region },
    { "NtGdiGetRegionData", nt_gdi_get_region_data },
    { "NtGdiCombineRgn", nt_gdi_combine_rgn },
    { "NtGdiGetRgnBox", nt_gdi_get_rgn_box },
    { "NtGdiOffsetRgn", nt_gdi_offset_rgn },
    { "NtGdiPtInRegion", nt_gdi_pt_in_region },
    { "NtGdiRectInRegion", nt_gdi_rect_in_region },
    { "NtGdiSetRectRgn", nt_gdi_set_rect_rgn },
    { "NtGdiEqualRgn", nt_gdi_equal_rgn },
    { "NtGdiFillRgn", nt_gdi_fill_rgn },
    { "NtGdiInvertRgn", nt_gdi_invert_rgn },
    { "NtGdiFrameRgn", nt_gdi_frame_rgn },
    { "NtGdiExcludeClipRect", nt_gdi_exclude_clip_rect },
    { "NtGdiOffsetClipRgn", nt_gdi_offset_clip_rgn },
    { "NtGdiSaveDC", nt_gdi_save_dc },
    { "NtGdiRestoreDC", nt_gdi_restore_dc },
    { "NtUserUnhookWindowsHookEx", nt_user_unhook_windows_hook_ex },
    { "NtUserCreateAcceleratorTable", nt_user_create_accelerator_table },
    { "NtUserCopyAcceleratorTable", nt_user_copy_accelerator_table },
    { "NtUserDestroyAcceleratorTable", nt_user_destroy_accelerator_table },
    { "NtUserTranslateAccelerator", nt_user_translate_accelerator },
    { "NtUserGetWindowPlacement", nt_user_get_window_placement },
    { "NtUserSetWindowPlacement", nt_user_set_window_placement },
    { "NtUserShowCaret", nt_user_show_caret },
    { "NtUserHideCaret", nt_user_hide_caret },
    { "NtAddAtom", nt_add_atom },
    { "NtFindAtom", nt_find_atom },
    { "NtDeleteAtom", nt_delete_atom },
    { "NtQueryInformationAtom", nt_query_information_atom },
    { "NtUserSetSystemTimer", nt_user_set_system_timer },
    { "NtUserKillTimer", nt_user_kill_timer },
    { "NtUserValidateTimerCallback", nt_user_validate_timer_callback },
    { "NtUserSetCursorIconData", nt_user_set_cursor_icon_data },
    { "NtGdiCreateCompatibleDC", nt_gdi_create_compatible_dc },
    { "NtGdiSelectBitmap", nt_gdi_select_bitmap },
    { "NtGdiGetDCforBitmap", nt_gdi_get_dc_for_bitmap },
    { "NtGdiBitBlt", nt_gdi_bit_blt },
    { "NtGdiStretchBlt", nt_gdi_stretch_blt },
    { "NtGdiMaskBlt", nt_gdi_mask_blt },
    { "NtGdiStretchDIBitsInternal", nt_gdi_stretch_dibits_internal },
    { "NtGdiSetDIBitsToDeviceInternal", nt_gdi_set_dibits_to_device_internal },
    { "NtGdiCreateBitmap", nt_gdi_create_bitmap },
    { "NtGdiGetBitmapBits", nt_gdi_get_bitmap_bits },
    { "NtGdiSetBitmapBits", nt_gdi_set_bitmap_bits },
    { "NtUserSelectPalette", nt_user_select_palette },
    { "NtGdiDoPalette", nt_gdi_do_palette },
    { "NtGdiCreatePaletteInternal", nt_gdi_create_palette_internal },
    { "NtGdiCreateCompatibleBitmap", nt_gdi_create_compatible_bitmap },
    { "NtGdiExtGetObjectW", nt_gdi_ext_get_object_w },
    { "NtGdiGetDeviceCaps", nt_gdi_get_device_caps },
    { "NtGdiCreateDIBitmapInternal", nt_gdi_create_dibitmap_internal },
    { "NtGdiCreatePen", nt_gdi_create_pen },
    { "NtGdiExtCreatePen", nt_gdi_ext_create_pen },
    { "NtGdiLineTo", nt_gdi_line_to },
    { "NtGdiRectangle", nt_gdi_rectangle },
    { "NtGdiEllipse", nt_gdi_ellipse },
    { "NtGdiRoundRect", nt_gdi_round_rect },
    { "NtGdiGradientFill", nt_gdi_gradient_fill },
    { "NtGdiArcInternal", nt_gdi_arc_internal },
    { "NtUserDisableThreadIme", nt_user_disable_thread_ime },
    { "NtUserGetThreadDesktop", nt_user_get_thread_desktop },
    { "NtUserGetProcessWindowStation", nt_user_get_process_window_station },
    { "NtUserOpenInputDesktop", nt_user_open_input_desktop },
    { "NtUserOpenDesktop", nt_user_open_desktop },
    { "NtUserOpenWindowStation", nt_user_open_window_station },
    { "NtUserCreateWindowStation", nt_user_create_window_station },
    { "NtUserCreateDesktop", nt_user_create_desktop },
    { "NtUserCloseDesktop", nt_user_desktop_true },
    { "NtUserCloseWindowStation", nt_user_desktop_true },
    { "NtUserSetThreadDesktop", nt_user_desktop_true },
    { "NtUserSetProcessWindowStation", nt_user_desktop_true },
    { "NtUserSwitchDesktop", nt_user_desktop_true },
    { "NtUserGetObjectInformation", nt_user_get_object_information },
    { "NtGdiPolyPolyDraw", nt_gdi_poly_poly_draw },
    { "NtGdiBeginPath", nt_gdi_begin_path },
    { "NtGdiEndPath", nt_gdi_end_path },
    { "NtGdiAbortPath", nt_gdi_abort_path },
    { "NtGdiCloseFigure", nt_gdi_close_figure },
    { "NtGdiFillPath", nt_gdi_fill_path },
    { "NtGdiStrokePath", nt_gdi_stroke_path },
    { "NtGdiStrokeAndFillPath", nt_gdi_stroke_and_fill_path },
    { "NtGdiPathToRegion", nt_gdi_path_to_region },
    { "NtGdiSelectClipPath", nt_gdi_select_clip_path },
    { "NtGdiPolyDraw", nt_gdi_poly_draw },
    { "NtGdiCreatePatternBrushInternal", nt_gdi_create_pattern_brush_internal },
    { "NtGdiGetDCObject", nt_gdi_get_dc_object },
    { "NtGdiGetGlyphIndicesW", nt_gdi_get_glyph_indices_w },
    { "NtGdiGetFontData", nt_gdi_get_font_data },
    { "NtGdiAddFontResourceW", nt_gdi_add_font_resource_w },
    { "NtGdiRemoveFontResourceW", nt_gdi_remove_font_resource_w },
    { "NtGdiAddFontMemResourceEx", nt_gdi_add_font_mem_resource_ex },
    { "NtGdiRemoveFontMemResourceEx", nt_gdi_remove_font_mem_resource_ex },
    { "NtGdiGetFontResourceInfoInternalW", nt_gdi_get_font_resource_info_internal_w },
    { "NtGdiGetDCDword", nt_gdi_get_dc_dword },
    { "NtGdiGetAndSetDCDword", nt_gdi_get_and_set_dc_dword },
    { "NtGdiExtEscape", nt_gdi_ext_escape },
    { "NtGdiGetDeviceGammaRamp", nt_gdi_get_device_gamma_ramp },
    { "NtGdiSetDeviceGammaRamp", nt_gdi_set_device_gamma_ramp },
    { "NtUserDestroyCursor", nt_user_destroy_cursor },
    { "NtUserGetIconSize", nt_user_get_icon_size },
    { "NtUserGetIconInfo", nt_user_get_icon_info },
    { "NtUserGetCursorFrameInfo", nt_user_get_cursor_frame_info },
    { "NtUserGetGUIThreadInfo", nt_user_get_gui_thread_info },
    { "NtUserGetCursorInfo", nt_user_get_cursor_info },
    { "NtUserClipCursor", nt_user_clip_cursor },
    { "NtUserGetClipCursor", nt_user_get_clip_cursor },
    { "NtUserGetDoubleClickTime", nt_user_get_double_click_time },
    { "NtUserGetCaretBlinkTime", nt_user_get_caret_blink_time },
    { "NtUserGetKeyNameText", nt_user_get_key_name_text },
    { "NtUserPaintDesktop", nt_user_paint_desktop },
    { "NtUserEnumDisplayMonitors", nt_user_enum_display_monitors },
    { "NtUserCallHwndOpt", nt_user_call_hwnd_opt },
    { "NtUserRegisterHotKey", nt_user_register_hot_key },
    { "NtUserWindowFromPoint", nt_user_window_from_point },
    { "NtUserUnregisterClass", nt_user_unregister_class },
    { "NtUserChildWindowFromPointEx", nt_user_child_window_from_point_ex },
    { "NtUserUnregisterHotKey", nt_user_unregister_hot_key },
    { "NtUserSetShellWindowEx", nt_user_set_shell_window_ex },
    { "NtUserSetWindowRgn", nt_user_set_window_rgn },
    { "NtUserEnumDisplayDevices", nt_user_enum_display_devices },
    { "NtUserSetCursor", nt_user_set_cursor },
    { "NtUserSetActiveWindow", nt_user_set_active_window },
    { "NtUserGetForegroundWindow", nt_user_get_foreground_window },
    { "NtUserSystemParametersInfo", nt_user_system_parameters_info },
    { "NtUserThunkedMenuItemInfo", nt_user_thunked_menu_item_info },
    { "NtUserDestroyMenu", nt_user_destroy_menu },
    { "NtUserDeleteMenu", nt_user_delete_menu },
    { "NtUserRemoveMenu", nt_user_remove_menu },
    { "NtUserCheckMenuItem", nt_user_check_menu_item },
    { "NtUserEnableMenuItem", nt_user_enable_menu_item },
    { "NtUserSetMenuDefaultItem", nt_user_set_menu_default_item },
    { "NtUserThunkedMenuInfo", nt_user_thunked_menu_info },
    { "NtUserTrackPopupMenuEx", nt_user_track_popup_menu_ex },
    { "NtUserEndMenu", nt_user_end_menu },
    { "NtUserSetMenu", nt_user_set_menu },
    { "NtUserGetMenuItemRect", nt_user_get_menu_item_rect },
    { "NtUserGetMenuBarInfo", nt_user_get_menu_bar_info },
    { "NtUserHiliteMenuItem", nt_user_hilite_menu_item },
    { "NtUserGetSystemMenu", nt_user_get_system_menu },
    { "NtUserMoveWindow", nt_user_move_window },
    { "NtUserCallHwndLock", nt_user_call_hwnd_lock },
    { "NtUserInvalidateRect", nt_user_invalidate_rect },
    { "NtUserSetSysColors", nt_user_set_sys_colors },
    { "NtUserValidateRect", nt_user_validate_rect },
    { "NtUserRedrawWindow", nt_user_redraw_window },
    { "NtUserLockWindowUpdate", nt_user_lock_window_update },
    { "NtUserGetUpdateRect", nt_user_get_update_rect },
    { "NtUserGetUpdateRgn", nt_user_get_update_rgn },
    { "NtUserBeginPaint", nt_user_begin_paint },
    { "NtUserEndPaint", nt_user_end_paint },
    { "NtUserGetDC", nt_user_get_dc },
    { "NtUserGetWindowDC", nt_user_get_window_dc },
    { "NtUserDrawCaption", nt_user_draw_caption },
    { "NtUserCallHwndParam", nt_user_call_hwnd_param },
    { "NtDeviceIoControlFile", nt_device_io_control_file },
    { "NtCreateNamedPipeFile", nt_create_named_pipe_file },
    { "NtFsControlFile", nt_fs_control_file },
    { "NtUserBuildHwndList", nt_user_build_hwnd_list },
    { "NtUserSetScrollBarInfo", nt_user_set_scroll_bar_info },
    { "NtUserScrollWindowEx", nt_user_scroll_window_ex },
    { "NtUserSetProp", nt_user_set_prop },
    { "NtGdiGetCharSet", nt_gdi_get_char_set },
    { "NtGdiRectVisible", nt_gdi_rect_visible },
    { "NtGdiGetTextCharsetInfo", nt_gdi_get_text_charset_info },
    { "NtGdiGetFontRealizationInfo", nt_gdi_get_font_realization_info },
    { "NtGdiGetFontFileInfo", nt_gdi_get_font_file_info },
    { "NtGdiGetFontFileData", nt_gdi_get_font_file_info },
    { "NtGdiGetCharWidthInfo", nt_gdi_get_char_width_info },
    { "NtUserRemoveProp", nt_user_remove_prop },
    { "NtUserBuildPropList", nt_user_build_prop_list },
    { "NtUserGetDCEx", nt_user_get_dc_ex },
    { "NtUserDispatchMessage", nt_user_dispatch_message },
    { "NtGdiPatBlt", nt_gdi_pat_blt },
    { "NtGdiFlush", nt_gdi_flush },
    { "NtGdiFlushUserBatch", nt_gdi_flush },
    { "NtGdiGetPixel", nt_gdi_get_pixel },
    { "NtGdiSetPixel", nt_gdi_set_pixel },
    { "NtGdiTransformPoints", nt_gdi_transform_points },
    { "NtGdiGetDIBitsInternal", nt_gdi_get_dibits_internal },
    { "NtGdiGetAppClipBox", nt_gdi_get_app_clip_box },
    { "NtGdiCreateSolidBrush", nt_gdi_create_solid_brush },
    { "NtGdiGetStockObject", nt_gdi_get_stock_object },
    { "NtGdiDeleteObjectApp", nt_gdi_delete_object_app },
    { "NtGdiExtTextOutW", nt_gdi_ext_text_out_w },
    { "NtGdiHfontCreate", nt_gdi_hfont_create },
    { "NtGdiSelectFont", nt_gdi_select_font },
    { "NtGdiGetTextMetricsW", nt_gdi_get_text_metrics_w },
    { "NtGdiGetFontFamilyInfo", nt_gdi_get_font_family_info },
    { "NtGdiSetLayout", nt_gdi_set_layout },
    { "NtGdiGetOutlineTextMetricsInternalW", nt_gdi_get_outline_text_metrics_internal_w },
    { "NtGdiGetTransform", nt_gdi_get_transform },
    { "NtGdiGetTextExtent", nt_gdi_get_text_extent },
    { "NtGdiGetTextExtentExW", nt_gdi_get_text_extent_ex_w },
    { "NtGdiGetCharWidthW", nt_gdi_get_char_width_w },
    { "NtGdiGetCharABCWidthsW", nt_gdi_get_char_abc_widths_w },
    { "NtGdiGetTextFaceW", nt_gdi_get_text_face_w },
    { "NtGdiCreateRectRgn", nt_gdi_create_rect_rgn },
    { "NtGdiExtSelectClipRgn", nt_gdi_ext_select_clip_rgn },
    { "NtGdiIntersectClipRect", nt_gdi_intersect_clip_rect },
    { "NtGdiGetRandomRgn", nt_gdi_get_random_rgn },
    { "NtGdiGetNearestColor", nt_gdi_get_nearest_color },
    { "NtGdiGetGlyphOutline", nt_gdi_get_glyph_outline },
    { "NtSetInformationFile", nt_set_information_file },
    { "NtOpenThreadToken", nt_open_thread_token },
    { "NtOpenThreadTokenEx", nt_open_thread_token_ex },
    { "NtQueryObject", nt_query_object },
    { "NtOpenProcess", nt_open_process },
    { "NtOpenThread", nt_open_thread },
    { "NtCreateJobObject", nt_create_job_object },
    { "NtSetInformationJobObject", nt_set_information_job_object },
    { "NtQueryInformationJobObject", nt_query_information_job_object },
    { "NtAssignProcessToJobObject", nt_assign_process_to_job_object },
    { "NtOpenProcessToken", nt_open_process_token },
    { "NtOpenProcessTokenEx", nt_open_process_token_ex },
    { "NtDuplicateToken", nt_duplicate_token },
    { "NtFilterToken", nt_filter_token },
    { "NtQueryInformationToken", nt_query_information_token },
    { "NtQuerySecurityObject", nt_query_security_object },
    { "NtSetSecurityObject", nt_set_security_object },
    { "NtSetInformationToken", nt_set_information_token },
    { "NtAdjustPrivilegesToken", nt_adjust_privileges_token },
    { "NtPrivilegeCheck", nt_privilege_check },
    { "NtAccessCheck", nt_access_check },
    { "NtUserProcessConnect", nt_user_process_connect },
    { "NtUserInitializeClientPfnArrays", nt_user_initialize_client_pfn_arrays },
    { "NtQuerySymbolicLinkObject", nt_query_symbolic_link_object },
    { "NtPlugPlayControl", nt_plug_play_control },
    { "NtGetPlugPlayEvent", nt_get_plug_play_event },
    { "NtQueryDefaultLocale", nt_query_default_locale },
    { "NtGetCurrentProcessorNumberEx", nt_get_current_processor_number_ex },
    { "NtGetNextProcess", nt_get_next_process },
    { "NtGetNextThread", nt_get_next_thread },
    { "NtInitializeNlsFiles", nt_initialize_nls_files },
    { "NtGetNlsSectionPtr", nt_get_nls_section_ptr },
    { "NtWow64Call", nt_wow64_call },          /* (NOT's own, 301: a 32-bit program's calls, 0200: nt_csr.c) */
    { "NtQueryDefaultUILanguage", nt_query_default_ui_language },
    { "NtQueryInstallUILanguage", nt_query_install_ui_language },
    { "NtAllocateVirtualMemory", nt_allocate_virtual_memory },
    { "NtFreeVirtualMemory", nt_free_virtual_memory },
    { "NtProtectVirtualMemory", nt_protect_virtual_memory },
    { "NtQueryVirtualMemory", nt_query_virtual_memory },
    { "NtFlushInstructionCache", nt_flush_instruction_cache },
    { "NtFlushVirtualMemory", nt_flush_virtual_memory },
    { "NtLockVirtualMemory", nt_lock_virtual_memory },
    { "NtUnlockVirtualMemory", nt_unlock_virtual_memory },
    { "NtReadFile", nt_read_file },
    { "NtWriteFile", nt_write_file },
    { "NtClose", nt_close },
    { "NtOpenFile", nt_open_file },
    { "NtCreateFile", nt_create_file },
    { "NtQueryAttributesFile", nt_query_attributes_file },
    { "NtQueryFullAttributesFile", nt_query_full_attributes_file },
    { "NtQueryInformationFile", nt_query_information_file },
    { "NtQueryVolumeInformationFile", nt_query_volume_information_file },
    { "NtCreateSection", nt_create_section },
    { "NtMapViewOfSection", nt_map_view_of_section },
    { "NtUnmapViewOfSection", nt_unmap_view_of_section },
    { "NtAreMappedFilesTheSame", nt_are_mapped_files_the_same },
    { "NtQuerySection", nt_query_section },
    { "NtQueryDirectoryFile", nt_query_directory_file },
    { "NtOpenKey", nt_open_key },
    { "NtOpenKeyEx", nt_open_key },
    { "NtOpenSection", nt_open_section },
    { "NtCreateKey", nt_create_key },
    { "NtQueryValueKey", nt_query_value_key },
    { "NtEnumerateValueKey", nt_enumerate_value_key },
    { "NtSetValueKey", nt_set_value_key },
    { "NtDeleteValueKey", nt_delete_value_key },
    { "NtDeleteKey", nt_delete_key },
    { "NtQueryKey", nt_query_key },
    { "NtEnumerateKey", nt_enumerate_key },
    { "NtFlushKey", nt_flush_key },
    { "NtNotifyChangeKey", nt_notify_change_key },
    { "NtNotifyChangeMultipleKeys", nt_notify_change_key },
    { "NtCreateEvent", nt_create_event },
    { "NtOpenEvent", nt_open_event },
    { "NtPulseEvent", nt_pulse_event },
    { "NtQueryEvent", nt_query_event },
    { "NtCreateMutant", nt_create_mutant },
    { "NtOpenMutant", nt_open_mutant },
    { "NtReleaseMutant", nt_release_mutant },
    { "NtQueryMutant", nt_query_mutant },
    { "NtCreateSemaphore", nt_create_semaphore },
    { "NtOpenSemaphore", nt_open_semaphore },
    { "NtReleaseSemaphore", nt_release_semaphore },
    { "NtQuerySemaphore", nt_query_semaphore },
    { "NtCreateTimer", nt_create_timer },
    { "NtOpenTimer", nt_open_timer },
    { "NtSetTimer", nt_set_timer },
    { "NtCancelTimer", nt_cancel_timer },
    { "NtQueryTimer", nt_query_timer },
    { "NtSignalAndWaitForSingleObject", nt_signal_and_wait_for_single_object },
    { "NtDuplicateObject", nt_duplicate_object },
    { "NtSetEvent", nt_set_event },
    { "NtResetEvent", nt_reset_event },
    { "NtClearEvent", nt_clear_event },
    { "NtWaitForSingleObject", nt_wait_for_single_object },
    { "NtWaitForMultipleObjects", nt_wait_for_multiple_objects },
    { "NtDelayExecution", nt_delay_execution },
    { "NtYieldExecution", nt_yield_execution },
    { "NtSetThreadExecutionState", nt_set_thread_execution_state },
    { "NtCreateKeyedEvent", nt_create_keyed_event },
    { "NtOpenKeyedEvent", nt_create_keyed_event },
    { "NtWaitForKeyedEvent", nt_wait_for_keyed_event },
    { "NtReleaseKeyedEvent", nt_release_keyed_event },
    { "NtQueryDebugFilterState", nt_query_debug_filter_state },
    { "NtOpenDirectoryObject", nt_open_directory_object },
    { "NtCreateDirectoryObject", nt_create_directory_object },
    { "NtRaiseHardError", nt_raise_hard_error },
    { "NtRaiseException", nt_raise_exception },
    { "NtContinue", nt_continue },
    { "NtCreateThread", nt_create_thread },
    { "NtResumeThread", nt_resume_thread },
    { "NtSuspendThread", nt_suspend_thread },
    { "NtTerminateThread", nt_terminate_thread },
    { "NtQueueApcThread", nt_queue_apc_thread },
    { "NtGetContextThread", nt_get_context_thread },
    { "NtSetContextThread", nt_set_context_thread },
    { "NtConnectPort", nt_connect_port },
    { "NtSecureConnectPort", nt_secure_connect_port },
    { "NtRequestWaitReplyPort", nt_request_wait_reply_port },
    { "NtCreatePort", nt_create_port },
    { "NtCreateProcessEx", nt_create_process_ex },
    { "NtSetInformationObject", nt_set_information_object },
    { "NtApphelpCacheControl", nt_apphelp_cache_control },
    { "NtAllocateLocallyUniqueId", nt_allocate_locally_unique_id },
    { "NtSetUuidSeed", nt_set_uuid_seed },
    { "NtPowerInformation", nt_power_information },
    { "NtCreateProcess", nt_create_process },
    { "NtReadVirtualMemory", nt_read_virtual_memory },
    { "NtWriteVirtualMemory", nt_write_virtual_memory },
    { "NtCreateIoCompletion", nt_create_io_completion },
    { "NtOpenIoCompletion", nt_open_io_completion },
    { "NtSetIoCompletion", nt_set_io_completion },
    { "NtRemoveIoCompletion", nt_remove_io_completion },
    { "NtQueryIoCompletion", nt_query_io_completion },
    { "NtFlushBuffersFile", nt_flush_buffers_file },
    { "NtNotifyChangeDirectoryFile", nt_notify_change_directory_file },
    { "NtCancelIoFile", nt_cancel_io_file },
    { "NtCancelIoFileEx", nt_cancel_io_file_ex },
    { "NtCreateWaitablePort", nt_create_port },
    { "NtListenPort", nt_listen_port },
    { "NtAcceptConnectPort", nt_accept_connect_port },
    { "NtCompleteConnectPort", nt_complete_connect_port },
    { "NtRequestPort", nt_request_port },
    { "NtReplyPort", nt_reply_port },
    { "NtReplyWaitReceivePort", nt_reply_wait_receive_port },
    { "NtReplyWaitReceivePortEx", nt_reply_wait_receive_port_ex },
    { "NtRegisterThreadTerminatePort", nt_register_thread_terminate_port },
    { 0, 0 }
};

/* int 0x2d: NT's debug service. 1: print (rcx the text, edx its length) */
static void debug_service(struct call *c)
{
    if (c->q.arg[0] == 1) {
        char text[512];
        size_t n = (uint32_t)c->q.arg[2] < sizeof text - 1 ? (uint32_t)c->q.arg[2] : sizeof text - 1;
        if (!peek(c->q.pid, c->q.arg[1], text, n)) {
            while (n && (text[n - 1] == '\n' || text[n - 1] == '\r'))
                n--;
            text[n] = 0;
            if (prof_enabled() && !strcmp(text, "not-prof-dump")) {
                prof_dump();
                extern void _mcleanup(void) __attribute__((weak));   /* (a -pg build: its gmon.out written now) */
                if (_mcleanup)
                    _mcleanup();
            }
            else if (prof_enabled() && !strcmp(text, "not-prof-reset")) {
                memset(prof, 0, sizeof prof);
                prof_done_n = prof_done_ns = 0;
            } else
                fprintf(stderr, "ros: %d: %s\n", c->q.pid, text);
        }
    }
    done(c, STATUS_SUCCESS);
}

static void call(struct call *c)
{
    if (c->q.nr == RULSW_NR_DEBUG_SERVICE) {
        debug_service(c);
        return;
    }
    if (c->q.nr == RULSW_NR_EXCEPTION) {
        exception(c);
        return;
    }
    if (c->q.nr == RULSW_NR_INTERRUPT) {
        thread_interrupted(c);
        return;
    }
    if (c->q.nr == RULSW_NR_THREAD_START) {
        thread_start(c);
        return;
    }
    const char *name = call_name(c->q.nr);
    static struct rulsw_req last;       /* (verbose: the same call again from the same thread, a polling loop:
                                           counted, not logged each time) */
    static unsigned again;
    int same = verbose && c->q.pid == last.pid && c->q.tid == last.tid && c->q.nr == last.nr &&
               !memcmp(c->q.arg, last.arg, sizeof last.arg);
    if (verbose && !same && again) {
        fprintf(stderr, "not:   (%u more)\n", again);
        again = 0;
    }
    if (same)
        again++;
    else if (verbose)
        last = c->q;
    if ((verbose && !same) || (!verbose && (c->traced = traced(name))))
        fprintf(stderr, "not: %d/%d %s(%#llx, %#llx, %#llx, %#llx | %#llx, %#llx, %#llx, %#llx)\n", c->q.pid, c->q.tid, name,
                (unsigned long long)c->q.arg[0], (unsigned long long)c->q.arg[1],
                (unsigned long long)c->q.arg[2], (unsigned long long)c->q.arg[3],
                (unsigned long long)arg(c, 4), (unsigned long long)arg(c, 5),
                (unsigned long long)arg(c, 6), (unsigned long long)arg(c, 7));   /* (| the stack's: maybe not args) */
    if (c->traced && traced("stack")) {  /* (NOT_TRACE=...,stack: each traced call's first 12 return addresses in
                                           modules on its stack: who made it, a hang's last call say) */
        uint64_t st[192];
        char line[1600], m[160];
        size_t o = (size_t)snprintf(line, sizeof line, "not:   stack:");
        if (!peek(c->q.pid, c->q.rsp, st, sizeof st))
            for (int i = 0, k = 0; i < 192 && k < 12 && o < sizeof line - 1; i++) {
                nt_where(c, st[i], m, sizeof m);
                if (m[0])
                    o += (size_t)snprintf(line + o, sizeof line - o, " %s", m), k++;
            }
        fprintf(stderr, "%s\n", line);
    }
    if (c->traced && traced("locks") && !strncmp(name, "NtWait", 6) && c->q.teb) {
        /* (NOT_TRACE=...,locks: with each traced wait, a WoW64 process's loader lock and PEB lock: owner, semaphore,
           lock count, its TEB32's thread id) */
        int32_t off = 0;
        uint32_t peb32 = 0, ll = 0, pl = 0, a[5] = { 0 }, b5[5] = { 0 }, me = 0;
        if (!peek(c->q.pid, c->q.teb + 0x180C, &off, 4) && off && !peek(c->q.pid, c->q.teb + off + 0x30, &peb32, 4) &&
            !peek(c->q.pid, peb32 + 0xA0, &ll, 4) && !peek(c->q.pid, peb32 + 0x1C, &pl, 4)) {
            peek(c->q.pid, ll, a, 20);
            peek(c->q.pid, pl, b5, 20);
            peek(c->q.pid, c->q.teb + off + 0x24, &me, 4);
            fprintf(stderr, "not:   thread %#x; loader lock %#x: owner %#x sem %#x count %d rec %d; peb lock %#x: owner %#x "
                    "sem %#x count %d\n", me, ll, a[3], a[4], (int)a[1], (int)a[2], pl, b5[3], b5[4], (int)b5[1]);
            uint64_t cpu = 0;
            uint32_t esp = 0, st[256];
            char line[1600], m[160];
            size_t o = (size_t)snprintf(line, sizeof line, "not:   32-bit stack:");
            if (!peek(c->q.pid, c->q.teb + 0x1488, &cpu, 8) && cpu && !peek(c->q.pid, cpu + 4 + 0xC4, &esp, 4) &&
                !peek(c->q.pid, esp, st, sizeof st))
                for (int i = 0, k = 0; i < 256 && k < 14 && o < sizeof line - 1; i++) {
                    nt_where(c, st[i], m, sizeof m);
                    if (m[0])
                        o += (size_t)snprintf(line + o, sizeof line - o, " %s", m), k++;
                }
            fprintf(stderr, "%s\n", line);
        }
    }
    int w32k = c->q.nr >= 0x1000;
    if (w32k)
        gdi_batch_flush(c);             /* (what gdi32 batched in the TEB runs first, in order) */
    if (!w32k && (!strncmp(name, "NtCreate", 8) || !strncmp(name, "NtOpen", 6)) && !strstr(name, "Token") &&
        strcmp(name, "NtCreateUserProcess")) {      /* (OBJECT_ATTRIBUTES: their third, a port's second) */
        uint64_t oa = arg(c, strstr(name, "Port") ? 1 : 2);
        uint32_t attrs = 0;
        c->inherit = oa && !peek(c->q.pid, oa + 0x18, &attrs, 4) && (attrs & 2 /* OBJ_INHERIT */);
    }
    if (!w32k && name[0] == 'N' && (strstr(name, "Process") || strstr(name, "VirtualMemory") ||
                                    strstr(name, "Section") || strstr(name, "Duplicate") || strstr(name, "CreateThread") ||
                                    !strcmp(name, "NtFlushInstructionCache"))) {
        /* (a real handle to its own process, OpenProcess's of itself, as the pseudo-handle -1 for the calls that
           take a process: the process argument's index (NtMapViewOfSection's second, NtCreateThread(Ex)'s fourth,
           NtDuplicateObject's first and third) */
        int at[2] = { 0, -1 };
        if (!strcmp(name, "NtMapViewOfSection") || !strcmp(name, "NtMapViewOfSectionEx"))
            at[0] = 1;
        else if (!strncmp(name, "NtCreateThread", 14))
            at[0] = 3;
        else if (!strcmp(name, "NtDuplicateObject"))
            at[1] = 2;
        else if (!strcmp(name, "NtOpenProcess") || !strncmp(name, "NtCreateProcess", 15) ||
                 !strcmp(name, "NtCreateUserProcess") || !strcmp(name, "NtCreateSection") ||
                 !strcmp(name, "NtOpenSection") || !strcmp(name, "NtQuerySection") || !strcmp(name, "NtExtendSection"))
            at[0] = -1;
        for (int k = 0; k < 2; k++)
            if (at[k] >= 0 && c->q.arg[at[k]] != (uint64_t)-1 && proc_handle_is_self(c->q.pid, c->q.arg[at[k]]))
                c->q.arg[at[k]] = (uint64_t)-1;
    }
    serving = c;
    struct prof *pf = prof_enabled() ? prof_of(c->q.nr) : 0;
    uint64_t p0 = pf ? mono_ns(CLOCK_MONOTONIC) : 0, p1 = 0, p2 = 0;
    /* (each number's handler found by name once, then kept: -1 none, else its index + 1) */
    static int16_t by_nr[NT_NCALLS + W32K_NCALLS];
    int slot = c->q.nr >= 0x1000 && c->q.nr - 0x1000 < W32K_NCALLS ? NT_NCALLS + (int)(c->q.nr - 0x1000)
             : c->q.nr < NT_NCALLS ? (int)c->q.nr : -1;
    if (slot >= 0 && !by_nr[slot]) {
        by_nr[slot] = -1;
        for (int i = 0; table[i].name; i++)
            if (!strcmp(table[i].name, name) && table[i].h) {
                by_nr[slot] = (int16_t)(i + 1);
                break;
            }
    }
    for (int i = slot >= 0 ? (by_nr[slot] > 0 ? by_nr[slot] - 1 : (int)(sizeof table / sizeof table[0]) - 1) : 0;
         table[i].name; i++)
        if ((slot >= 0 || !strcmp(table[i].name, name)) && table[i].h) {
            if (pf)
                p1 = mono_ns(CLOCK_MONOTONIC);
            table[i].h(c);
            serving = 0;                /* (c may be gone: answered) */
            if (pf)
                p2 = mono_ns(CLOCK_MONOTONIC);
            if (w32k)
                display_flush();
            if (pf) {
                uint64_t p3 = mono_ns(CLOCK_MONOTONIC);
                pf->n++, pf->find += p1 - p0, pf->run += p2 - p1, pf->flush += p3 - p2;
            }
            return;
        }
    serving = 0;
    fprintf(stderr, "not: not implemented: %s (%llu)\n", name, (unsigned long long)c->q.nr);
    if (c->q.nr >= 0x1000)
        done_value(c, 0);               /* (win32k's: a value, 0 its failure: handles, atoms, BOOLs) */
    else
        done(c, STATUS_NOT_IMPLEMENTED);
}

/* a 32-bit program's win32k call (NtWow64Call kind 6, 0200): its i386 number made x64's, its arguments (a32: as
   pushed) widened, a value from 0xFFFFFF00 up sign-extended (HWND_MESSAGE, -1 handles); then as any win32k call. Its
   pointers stay 32-bit: the handlers that read structures through them know c->wow */
void wow64_w32k(struct call *c, uint32_t nr32, const uint32_t *a32, int n)
{
    if (nr32 >= W32K32_NCALLS || w32k32_calls[nr32].nr < 0) {
        fprintf(stderr, "not: a 32-bit win32k call %#x: none\n", nr32 + 0x1000);
        done_value(c, 0);
        return;
    }
    int k = w32k32_calls[nr32].nargs;
    c->q.nr = 0x1000 + (uint64_t)w32k32_calls[nr32].nr;
    for (int i = 0; i < 4; i++)
        c->q.arg[i] = i < k && i < n ? (a32[i] >= 0xFFFFFF00u ? (uint64_t)(int64_t)(int32_t)a32[i] : a32[i]) : 0;
    c->sa_n = k > 4 ? k - 4 : 0;
    for (int i = 0; i < c->sa_n && 4 + i < n; i++)
        c->sa[i] = a32[4 + i] >= 0xFFFFFF00u ? (uint64_t)(int64_t)(int32_t)a32[4 + i] : a32[4 + i];
    c->wow = 1;
    w32k32_mirror();                    /* (what 64-bit processes changed: there for it) */
    if (w32k32_args_in(c) < 0) {
        done_value(c, 0);
        return;
    }
    call(c);
}

/* the shared time page (kusd.h): made, filled; 0 if it cannot be (then peload's copies are still) */
static volatile uint8_t *kusd_open(void)
{
    const char *path = getenv("NOT_KUSER") ? getenv("NOT_KUSER") : KUSD_PATH;
    mkdir("/run", 0755);
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || ftruncate(fd, 0x1000) < 0) {
        fprintf(stderr, "not: %s: %s (the time page: per process, not kept current)\n", tmp, strerror(errno));
        if (fd >= 0)
            close(fd);
        return 0;
    }
    uint8_t *k = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (k == MAP_FAILED)
        return 0;
    kusd_fill(k);
    if (rename(tmp, path) < 0) {        /* (whole, once there) */
        unlink(tmp);
        munmap(k, 0x1000);
        return 0;
    }
    return k;
}

/* ---- the counter's mapping (kusd.h): measured, checked, published ----
   A pair is the counter and CLOCK_MONOTONIC read together (of five, the
   one with the two counter reads closest). The rate: from the first pair
   to the newest, so it sharpens with time. Each second the mapping is
   anchored anew where it stands (continuous: the time never steps back)
   with a slope that makes up the error over the next second; an error
   over 1 ms (a suspend, a counter not steady) drops it until measured
   again. */

static volatile sig_atomic_t end_sig;   /* SIGHUP or SIGTERM had (the session's or the system's end) */
static uint64_t ending;                 /* then: NOT goes by this time at the latest */
static void on_end(int s) { end_sig = s; }

static uint64_t mono_ns(int clock)
{
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t mono_cache;

/* the calls not answered yet, for SIGUSR2's dump (ticket 0127): each request's tag, who asked, what, since when;
   copies, so a call freed without done() (a thread gone) is never read */
#define NLIVE 2048
static struct live { uint64_t tag, nr, a0, a1, t; int32_t pid, tid; } live[NLIVE];

static unsigned live_slot(uint64_t tag)  /* (where a tag's search starts: each reply finds its own at once, 0155) */
{
    return (unsigned)((tag * 0x9E3779B97F4A7C15ull) >> 53) & (NLIVE - 1);
}

static void live_add(const struct rulsw_req *q)
{
    for (unsigned n = 0, at = live_slot(q->tag); n < NLIVE; n++, at = (at + 1) & (NLIVE - 1))
        if (!live[at].tag) {
            live[at] = (struct live){ q->tag, q->nr, q->arg[0], q->arg[1], mono_cache, q->pid, q->tid };
            return;
        }
}

static void live_del(uint64_t tag)
{
    for (unsigned n = 0, at = live_slot(tag); tag && n < NLIVE; n++, at = (at + 1) & (NLIVE - 1))
        if (live[at].tag == tag) {      /* (past freed slots too: one freed after this was added may lie before it) */
            live[at].tag = 0;
            return;
        }
}

static volatile sig_atomic_t dump_asked;
static void on_usr2(int sig)
{
    (void)sig;
    dump_asked = 1;
}

/* SIGUSR2: every call older than a second, then the consoles' own state (nt_con.c) */
static void live_dump(void)
{
    uint64_t now = mono_ns(CLOCK_MONOTONIC);
    int n = 0;
    fprintf(stderr, "not: dump: calls waiting over 1 s:\n");
    for (int i = 0; i < NLIVE; i++)
        if (live[i].tag && kill(live[i].pid, 0) && errno == ESRCH)
            live[i].tag = 0;            /* (its process gone without a GONE for it: NtContinue's, a thread's end) */
        else if (live[i].tag && now - live[i].t > 1000000000ull && strcmp(call_name(live[i].nr), "NtContinue")) {
            uint32_t api = 0;           /* (a port's message: its CSR API number, server << 16 | call) */
            if (!strcmp(call_name(live[i].nr), "NtRequestWaitReplyPort"))
                peek(live[i].pid, live[i].a1 + 0x30, &api, 4);
            fprintf(stderr, "not: dump:   %d/%d %s (%#llx %#llx) api %#x for %llu ms\n", live[i].pid, live[i].tid,
                    call_name(live[i].nr), (unsigned long long)live[i].a0, (unsigned long long)live[i].a1, api,
                    (unsigned long long)((now - live[i].t) / 1000000));
            n++;
        }
    fprintf(stderr, "not: dump: %d\n", n);
    threads_show();                     /* (and where each thread is, as it stops: a spin in user mode too) */
    con_dump();
}

/* NOT_TRACE="NAME,NAME..." (prefixes; "wndproc": the window procedures called; "exception": the faults): those calls logged, verbose or not
   (a lighter log than verbose's, which a slow console cuts short) */
int traced(const char *name)
{
    static const char *t;
    static int init;
    if (!init)
        init = 1, t = getenv("NOT_TRACE");
    for (const char *p = t; p && *p;) {
        size_t n = strcspn(p, ",");
        if (n && !strncmp(name, p, n))
            return 1;
        p += n + (p[n] == ',');
    }
    return 0;
}

static volatile sig_atomic_t verbose_flip;      /* (SIGUSR1: verbose on or off, from then: one program's calls logged) */
static void on_usr1(int sig)
{
    (void)sig;
    verbose_flip = 1;
}

/* not-start, beside NOT's helpers (tickets 0098, 0099): ReactOS's service manager and lsass started, then its COM
   DLLs registered (not-register, the first start only); in the background (it runs NT programs, which NOT serves),
   detached. NOT_START=0: not at all (NOT_SERVICES=0, NOT_REGISTER=0: either left out) */
static void session_start(void)
{
    const char *r = getenv("NOT_ROOT"), *no = getenv("NOT_START");
    char path[512];
    if (no && !strcmp(no, "0"))
        return;
    snprintf(path, sizeof path, "%s/not-start", r ? r : "/usr/lib/not");
    if (access(path, X_OK))
        return;
    pid_t p = fork();
    if (p == 0) {
        if (fork() == 0) {              /* (a grandchild: nobody's to wait for) */
            setsid();
            for (int fd = 3; fd < 1024; fd++)
                close(fd);              /* (not /dev/rulsw, not the display's sockets: NOT's own) */
            execl(path, path, (char *)0);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0)
        waitpid(p, 0, 0);
}

uint64_t not_mono(void)
{
    return mono_cache ? mono_cache : (mono_cache = mono_ns(CLOCK_MONOTONIC));
}

static void pair(uint64_t *tsc, uint64_t *ns)
{
    uint64_t best = ~0ull;
    *tsc = *ns = 0;
    for (int i = 0; i < 5; i++) {
        uint64_t a = kusd_rdtsc(), n = mono_ns(CLOCK_MONOTONIC), b = kusd_rdtsc();
        if (b - a < best) {
            best = b - a;
            *tsc = a + (b - a) / 2;
            *ns = n;
        }
    }
}

static void clock_publish(volatile uint8_t *k)
{
    static uint64_t t1, n1, last;
    volatile struct kusd_clock *c = (volatile struct kusd_clock *)(k + KUSD_CLOCK);
    uint64_t t = 0, n = 0;
    if (t1 && not_mono() >= last && not_mono() - last < 1000000000ull)
        return;                         /* (measured once a second: pair() reads the clock five times) */
    pair(&t, &n);
    if (!t1 || n < n1) {                /* (start, or measure again) */
        t1 = t;
        n1 = n;
        last = n;
        return;
    }
    if (n - last < 1000000000ull)
        return;
    last = n;
    if (n - n1 < 1000000000ull || t <= t1)
        return;
    uint64_t hz = (uint64_t)((unsigned __int128)(t - t1) * 1000000000ull / (n - n1));
    int64_t real_off = (int64_t)(mono_ns(CLOCK_REALTIME) - mono_ns(CLOCK_MONOTONIC));
    uint64_t at = n, ok = 1;
    if (c->valid) {
        uint64_t p = n;
        kusd_clock_read(k, &p, 0);      /* where the mapping stands (now: about t) */
        int64_t err = (int64_t)(n - p);
        if (err > 1000000 || err < -1000000)
            ok = 0;
        else
            at = p;                     /* keep on from there, slewed: */
        if (ok) {
            /* over the next second (hz counts) cover 1 s + err */
            int64_t span = 1000000000 + err;
            uint64_t mult = (uint64_t)(((unsigned __int128)(uint64_t)span << 32) / hz);
            c->seq++;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            c->tsc0 = t;
            c->ns0 = at;
            c->mult = mult;
            c->real_off = real_off;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            c->seq++;
            return;
        }
    }
    c->seq++;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    c->valid = ok;
    c->tsc0 = t;
    c->ns0 = n;
    c->mult = (uint64_t)(((unsigned __int128)1000000000ull << 32) / hz);
    c->real_off = real_off;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    c->seq++;
    if (!ok) {                          /* measured anew from here */
        fprintf(stderr, "not: the counter strayed from the clock: its mapping dropped, measured again\n");
        t1 = 0;
    } else if (verbose)
        fprintf(stderr, "not: time-stamp counter: %llu Hz, published\n", (unsigned long long)hz);
}

/* NOT's own fault: where (the address, the call chain: addr2line -e not), then the default (a core, the status) */
static void fault(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    void *pcs[32];
    char line[64];
    int n = backtrace(pcs, 32);
    int k = snprintf(line, sizeof line, "not: signal %d at %p; chain:\n", sig, si->si_addr);
    if (write(2, line, (size_t)k) < 0)
        _exit(128 + sig);
    backtrace_symbols_fd(pcs, n, 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main(int argc, char **argv)
{
    {
        struct sigaction sa = { 0 };
        sa.sa_sigaction = fault;
        sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigaction(SIGSEGV, &sa, 0);
        sigaction(SIGBUS, &sa, 0);
        sigaction(SIGFPE, &sa, 0);
        sigaction(SIGILL, &sa, 0);
        sigaction(SIGABRT, &sa, 0);
    }
    {                                   /* (the names before 2026-12-08, NNT_*: as NOT_*, unless those are set) */
        extern char **environ;
        char *old[32];
        int n = 0;
        for (char **e = environ; *e && n < 32; e++)
            if (!strncmp(*e, "NNT_", 4) && strchr(*e, '='))
                old[n++] = strdup(*e);
        for (int i = 0; i < n; i++) {
            if (!old[i])
                continue;
            char *eq = strchr(old[i], '=');
            *eq = 0;
            char name[128];
            snprintf(name, sizeof name, "NOT_%s", old[i] + 4);
            setenv(name, eq + 1, 0);
            free(old[i]);
        }
    }
    verbose = argc > 1 && !strcmp(argv[1], "-v") ? 1 : argc > 1 && !strcmp(argv[1], "-vv") ? 2 : 0;
    signal(SIGUSR1, on_usr1);
    signal(SIGUSR2, on_usr2);           /* (the waiting calls dumped: 0127) */
    dev = open("/dev/rulsw", O_RDWR);
    if (dev < 0) {
        perror("not: /dev/rulsw");
        return 1;
    }
    volatile uint8_t *kusd = kusd_open();
    reg_init();
    profiles_init();
    ports_init();
    w32k_init();
    {   /* SIGHUP: the session's end (logoff), SIGTERM: the system's (shutdown): the consoles' processes told, NOT
           goes when they are gone (ended after Windows' time if they stay) */
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_end;
        sigaction(SIGHUP, &sa, 0);
        sigaction(SIGTERM, &sa, 0);
    }
    fprintf(stderr, "not: ready (%d NT calls known)\n", NT_NCALLS);
    session_start();
    int stats = getenv("NOT_STATS") != 0;     /* (NOT_STATS: where its time goes, said every second) */
    uint64_t st_t[4] = { 0 }, st_n = 0, st_last = mono_ns(CLOCK_MONOTONIC), st_a = 0, st_k[8] = { 0 };
    static uint64_t st_nr[NT_NCALLS + 1], st_nrn[NT_NCALLS + 1];
    for (;;) {
        if (stats) {
            uint64_t t = mono_ns(CLOCK_MONOTONIC);
            if (t - st_last >= 1000000000ull && st_n) {
                int ncl = 0;
                for (int i = 0; i < NPROC; i++)
                    ncl += clients[i].pid != 0;
                fprintf(stderr, "not: stats: %llu requests; per request: ticks %llu ns, poll %llu ns, serving %llu ns; "
                        "%d processes, %d with win32k\n",
                        (unsigned long long)st_n, (unsigned long long)(st_t[0] / st_n),
                        (unsigned long long)(st_t[1] / st_n), (unsigned long long)(st_t[2] / st_n), ncl, w32k_procs());
                fprintf(stderr, "not: stats: ticks: waits %llu reg %llu timers %llu pipes %llu ports %llu procs %llu kusd %llu fds %llu ns\n",
                        (unsigned long long)(st_k[0] / st_n), (unsigned long long)(st_k[1] / st_n), (unsigned long long)(st_k[2] / st_n),
                        (unsigned long long)(st_k[3] / st_n), (unsigned long long)(st_k[4] / st_n), (unsigned long long)(st_k[5] / st_n),
                        (unsigned long long)(st_k[6] / st_n), (unsigned long long)(st_k[7] / st_n));
                for (int top = 0; top < 6; top++) {     /* (the calls most of the serving went to) */
                    int b = -1;
                    for (int i = 0; i <= NT_NCALLS; i++)
                        if (st_nr[i] && (b < 0 || st_nr[i] > st_nr[b]))
                            b = i;
                    if (b < 0)
                        break;
                    fprintf(stderr, "not: stats:   %s: %llu calls, %llu ns each\n", call_name((uint64_t)b),
                            (unsigned long long)st_nrn[b], (unsigned long long)(st_nr[b] / st_nrn[b]));
                    st_nr[b] = 0;
                }
                memset(st_nr, 0, sizeof st_nr), memset(st_nrn, 0, sizeof st_nrn), memset(st_k, 0, sizeof st_k);
                memset(st_t, 0, sizeof st_t), st_n = 0, st_last = t;
            }
            st_a = t;
        }
        if (end_sig) {
            int left = con_session_end(end_sig == SIGHUP ? 5 /* CTRL_LOGOFF_EVENT */ : 6 /* CTRL_SHUTDOWN_EVENT */);
            if (!ending)
                ending = mono_ns(CLOCK_MONOTONIC) + 25000000000ull, fprintf(stderr, "not: %s: ending\n",
                                                                         end_sig == SIGHUP ? "hangup" : "terminate");
            if (!left || mono_ns(CLOCK_MONOTONIC) > ending)
                return 0;
        }
        mono_cache = mono_ns(CLOCK_MONOTONIC);
        struct rulsw_req q;
        static struct pollfd pf[2 + 257];
        pf[0] = (struct pollfd){ dev, POLLIN, 0 }, pf[1] = (struct pollfd){ display_fd(), POLLIN, 0 };
#define ST_LAP(i) do { if (stats) { uint64_t t_ = mono_ns(CLOCK_MONOTONIC); st_k[i] += t_ - st_l; st_l = t_; } } while (0)
        uint64_t st_l = st_a;
        if (dump_asked) {
            dump_asked = 0;
            live_dump();
        }
        if (verbose_flip) {
            verbose_flip = 0;
            verbose = !verbose;
            fprintf(stderr, "not: verbose %s\n", verbose ? "on" : "off");
        }
        int ms = waits_expire(), am = afd_tick(), cm = con_tick();
        ST_LAP(0);
        if (am >= 0 && (ms < 0 || am < ms))
            ms = am;
        if (cm >= 0 && (ms < 0 || cm < ms))
            ms = cm;
        reg_tick();
        ST_LAP(1);
        win_timers();
        ST_LAP(2);
        pipes_tick();
        ST_LAP(3);
        ports_tick();
        ST_LAP(4);
        procs_tick();
        ST_LAP(5);
        if (kusd) {
            static uint64_t last_tick;  /* (once a tick, as NT's: not on every call NOT serves) */
            uint64_t now = not_mono();
            if (now - last_tick >= 15625000) {
                kusd_update(kusd);
                last_tick = now;
            }
            static uint64_t last_tz;    /* (the host's time zone, once a second: changes, DST: nt_tz.c, 0117) */
            if (!last_tz || now - last_tz >= 1000000000) {
                int64_t bias;
                uint32_t id;
                tz_tick();
                tz_now(&bias, &id);
                kusd_time(kusd, 0x020, (uint64_t)bias);     /* TimeZoneBias */
                kusd_w32(kusd, 0x240, id);                  /* TimeZoneId */
                last_tz = now;
            }
            clock_publish(kusd);
            if (ms < 0 || ms > 16)
                ms = 16;                /* (a tick: the time page stays current) */
        }
        ST_LAP(6);
        int ns = afd_pollfds(pf + 2, 248);     /* (Winsock's sockets: nt_afd.c) */
        int nc = con_pollfds(pf + 2 + ns, 8);  /* (consoles' terminals: nt_con.c) */
        int nw = dirwatch_pollfd(pf + 2 + ns + nc);    /* (directories watched: nt_dirwatch.c) */
        ST_LAP(7);
        uint64_t st_b = stats ? mono_ns(CLOCK_MONOTONIC) : 0;
        int r = poll(pf, 2 + (nfds_t)ns + (nfds_t)nc + (nfds_t)nw, ms);     /* (a display fd of -1: not polled) */
        mono_cache = mono_ns(CLOCK_MONOTONIC);
        uint64_t st_c = stats ? mono_cache : 0;
        if (r <= 0) {
            if (r < 0 && errno != EINTR) {
                perror("not: poll");
                return 1;
            }
            continue;
        }
        if (ns)
            afd_polled(pf + 2, ns);
        if (nc)
            con_polled(pf + 2 + ns, nc);
        if (nw)
            dirwatch_polled(pf + 2 + ns + nc);
        if (pf[1].fd >= 0 && (pf[1].revents & (POLLIN | POLLHUP | POLLERR)))
            display_input();            /* (the display helper's input: messages queued for the windows) */
        if (!(pf[0].revents & POLLIN))
            continue;
        static struct rulsw_req qs[16];   /* (a kernel with 0156's batches gives every queued request that fits) */
        ssize_t n = read(dev, qs, sizeof qs);
        if (n < 0 && errno == EINTR)
            continue;
        if (stats)
            st_t[0] += st_b - st_a, st_t[1] += st_c - st_b, st_n++;
        if (n < (ssize_t)sizeof q || n % (ssize_t)sizeof q) {
            perror("not: read");
            return 1;
        }
        for (ssize_t qi = 0; qi < n / (ssize_t)sizeof q; qi++) {
            q = qs[qi];
            if (q.magic != RULSW_MAGIC) {
                perror("not: read");
                return 1;
            }
            if (q.kind == RULSW_CALL) {
                struct call *c = calloc(1, sizeof *c);
                if (!c) {
                    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_DONE, .tag = q.tag,
                                           .status = STATUS_INSUFFICIENT_RESOURCES };
                    if (write(dev, &r, sizeof r) < 0)
                        perror("not: write");
                    continue;
                }
                c->q = q;
                live_add(&q);
                {                           /* (the thread's TEB: thread_seen, once for each tid and TEB) */
                    static struct { int tid; uint64_t teb; } last[1024];
                    unsigned j = (unsigned)q.tid & 1023;
                    if (last[j].tid != q.tid || last[j].teb != q.teb) {
                        last[j].tid = q.tid, last[j].teb = q.teb;
                        thread_seen(q.pid, q.tid, q.teb);
                    }
                }
                call(c);
            } else if (q.kind == RULSW_RESULT) {
                struct call *c = call_of(q.tag);
                if (!c)
                    continue;
                c->q.result = q.result;
                serving = c;
                c->k(c, q.result);
                serving = 0;
            } else if (q.kind == RULSW_GONE) {
                live_del(q.tag);
                w32k_call_gone(q.tag);
                if (waits_gone(q.tag) || host_gone(q.tag) || pipes_gone(q.tag) || ports_gone(q.tag))
                    continue;
                struct call *c = call_of(q.tag);
                if (c) {
                    unask(c);
                    thread_forget(c);
                    free(c);
                }
            }
            if (stats) {
                uint64_t d = mono_ns(CLOCK_MONOTONIC) - st_c;
                st_t[2] += d;
                if (q.kind == RULSW_CALL || q.kind == RULSW_RESULT) {
                    uint64_t nr = q.nr < NT_NCALLS ? q.nr : NT_NCALLS;
                    st_nr[nr] += d, st_nrn[nr]++;
                }
            }
        }
    }
}
