/* NOT: named pipes (ticket 0084, M4): CreateNamedPipe, ConnectNamedPipe, CreateFile on \\.\pipe\..., ReadFile,
   WriteFile, PeekNamedPipe, TransactNamedPipe, WaitNamedPipe, DisconnectNamedPipe, SetNamedPipeHandleState,
   GetNamedPipeInfo, and CreatePipe's anonymous ones (named pipes under a made-up name).

   NOT is the pipe file system: a pipe's instances, their two ends and the data each end has to read are NOT's;
   reads and writes copy between the clients' memory and NOT's queues. Messages keep their bounds (a message
   pipe read in message mode: one message a read; a short buffer: STATUS_BUFFER_OVERFLOW, the rest next time);
   byte mode reads across them. A read with nothing to read, a ConnectNamedPipe with no client yet, a
   WaitNamedPipe with no free instance: on a synchronous handle the call stays (the thread waits in it), on an
   overlapped one it answers STATUS_PENDING and completes later (the IOSB written, the event set).

   An instance: listening from its creation (a client may connect before ConnectNamedPipe, which then says
   STATUS_PIPE_CONNECTED), connected, disconnected (DisconnectNamedPipe: its client cut off; a ConnectNamedPipe
   makes it listen again), closing (its client gone: what it wrote still readable, then STATUS_PIPE_BROKEN).
   Handles of a client cut off are a generation behind: they answer STATUS_PIPE_DISCONNECTED. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "not.h"

#define STATUS_PIPE_NOT_AVAILABLE 0xC00000ACu
#define STATUS_INSTANCE_NOT_AVAILABLE 0xC00000ABu
#define STATUS_PIPE_DISCONNECTED 0xC00000B0u
#define STATUS_PIPE_CLOSING 0xC00000B1u
#define STATUS_PIPE_CONNECTED 0xC00000B2u
#define STATUS_PIPE_LISTENING 0xC00000B3u
#define STATUS_IO_TIMEOUT 0xC00000B5u
#define STATUS_PIPE_EMPTY 0xC00000D9u
#define STATUS_PIPE_BROKEN 0xC000014Bu
#define STATUS_INVALID_DEVICE_REQUEST 0xC0000010u
#define STATUS_INVALID_PIPE_STATE 0xC00000ADu

#define FSCTL_PIPE_DISCONNECT 0x110004u
#define FSCTL_PIPE_LISTEN 0x110008u
#define FSCTL_PIPE_PEEK 0x11400Cu
#define FSCTL_PIPE_WAIT 0x110018u
#define FSCTL_PIPE_IMPERSONATE 0x11001Cu
#define FSCTL_PIPE_TRANSCEIVE 0x11C017u

enum { PS_DISCONNECTED = 1, PS_LISTENING, PS_CONNECTED, PS_CLOSING };   /* (NamedPipeState's values) */
enum { SERVER = 0, CLIENT = 1, ROOT = 2 };
/* a handle: x[0] the instance (0: the pipe file system's root), x[1] its end, x[2] flags, x[3] its generation */
enum { HF_SYNC = 1, HF_MESSAGE = 2, HF_NOWAIT = 4 };

struct pmsg {
    struct pmsg *next;
    uint32_t len, off;                  /* (off: read so far) */
    uint8_t data[];
};

struct pinst;
struct pipe {
    struct pipe *next;
    char name[256];
    int message;                        /* a message pipe (else bytes) */
    uint32_t max, n, quota[2];
    uint64_t timeout_ns;                /* (WaitNamedPipe's default) */
    struct pinst *insts;
};

struct pinst {
    struct pinst *next;
    struct pipe *p;
    int state, server_gone;
    int refs[2], stale;                 /* handles of each end; of clients cut off */
    uint32_t gen;
    struct pmsg *q[2], **qend[2];       /* q[e]: what end e has to read */
};

/* an operation waiting: a read (also TransactNamedPipe's), a listen, a WaitNamedPipe */
enum { OP_READ, OP_LISTEN, OP_WAIT };
struct pop {
    struct pop *next;
    int kind, end, flags;
    struct pinst *in;
    char name[256];                     /* (OP_WAIT) */
    uint64_t deadline;                  /* (OP_WAIT: CLOCK_MONOTONIC ns; 0 none) */
    struct call *c;                     /* synchronous: the call kept (answered when done) */
    int pid, tid;                       /* overlapped: where the answer goes */
    uint64_t h, apc, apcctx;            /* (overlapped: its handle, APC and context: the APC or the port's packet) */
    uint64_t buf, iosb;
    uint64_t iosb32;                    /* (overlapped, a WoW64 caller's: its own IO_STATUS_BLOCK32, written when done) */
    uint32_t len;
    struct obj *event;
    struct obj *fev;                    /* (overlapped: the handle's own, its file object's: set when done) */
};

static struct pipe *pipes;
static struct pop *ops;

static uint64_t mono(void)
{
    return not_mono();
}

static uint32_t write_iosb(int pid, uint64_t at, uint32_t st, uint64_t info)
{
    uint64_t io[2] = { st, info };
    if (at)
        poke(pid, at, io, sizeof io);
    return st;
}

/* a pipe's name in the pipe file system ("" its root); 0: not a pipe name */
static const char *pipe_name(const char *nt)
{
    static const char *pre[] = { "\\??\\pipe", "\\DosDevices\\pipe", "\\Device\\NamedPipe", "\\GLOBAL??\\pipe" };
    for (size_t i = 0; i < sizeof pre / sizeof *pre; i++) {
        size_t n = strlen(pre[i]);
        if (!strncasecmp(nt, pre[i], n) && (nt[n] == '\\' || !nt[n]))
            return nt[n] ? nt + n + 1 : nt + n;
    }
    return 0;
}

static struct pipe *pipe_find(const char *name)
{
    for (struct pipe *p = pipes; p; p = p->next)
        if (!strcasecmp(p->name, name))
            return p;
    return 0;
}

static int data_bytes(const struct pinst *in, int e, uint32_t *msgs, uint32_t *first)
{
    uint64_t n = 0;
    uint32_t m = 0;
    for (const struct pmsg *x = in->q[e]; x; x = x->next)
        n += x->len - x->off, m++;
    if (msgs)
        *msgs = m;
    if (first)
        *first = in->q[e] ? in->q[e]->len - in->q[e]->off : 0;
    return (int)(n > 0x7FFFFFFF ? 0x7FFFFFFF : n);
}

static void q_clear(struct pinst *in, int e)
{
    while (in->q[e]) {
        struct pmsg *x = in->q[e];
        in->q[e] = x->next;
        free(x);
    }
    in->qend[e] = &in->q[e];
}

/* (an instance no handle refers to any more: gone; its pipe with its last one) */
static void inst_maybe_free(struct pinst *in)
{
    if (in->refs[SERVER] || in->refs[CLIENT] || in->stale)
        return;
    for (struct pop *o = ops; o; o = o->next)
        if (o->in == in)
            return;                     /* (an operation still on it: when it ends) */
    q_clear(in, 0);
    q_clear(in, 1);
    struct pipe *p = in->p;
    for (struct pinst **pp = &p->insts; *pp; pp = &(*pp)->next)
        if (*pp == in) {
            *pp = in->next;
            break;
        }
    p->n--;
    free(in);
    if (!p->insts) {
        for (struct pipe **pp = &pipes; *pp; pp = &(*pp)->next)
            if (*pp == p) {
                *pp = p->next;
                break;
            }
        free(p);
    }
}

/* the state an end sees: a client cut off (a generation behind) disconnected, a server gone broken */
static int end_state(const struct pinst *in, int e, uint32_t gen)
{
    if (e == CLIENT && gen != in->gen)
        return PS_DISCONNECTED;
    if (e == CLIENT && in->server_gone)
        return PS_CLOSING;
    return in->state;
}

/* ---- the operations' answers ---- */

static void op_answer(struct pop *o, uint32_t st, uint64_t info)
{
    if (o->c)
        done(o->c, write_iosb(o->c->q.pid, arg(o->c, 4), st, info));
    else if (process_alive(o->pid)) {
        if (o->iosb32) {                /* (a 32-bit program's: wow64's 64-bit block was its call's, gone) */
            uint32_t io32[2] = { st, (uint32_t)info };
            poke(o->pid, o->iosb32, io32, sizeof io32);
        } else
            write_iosb(o->pid, o->iosb, st, info);
        if (o->event)
            event_obj_set(o->event, 1);
        if (o->apc)
            apc_queue(o->pid, o->tid, o->apc, o->apcctx, o->iosb32 ? o->iosb32 : o->iosb, 0);
        else
            file_port_post(o->pid, o->h, o->apcctx, st, info);
    }
    if (o->event)
        obj_put(o->event);
    if (o->fev) {
        event_obj_set(o->fev, 1);
        obj_put(o->fev);
    }
}

static void op_unlink(struct pop *o)
{
    for (struct pop **pp = &ops; *pp; pp = &(*pp)->next)
        if (*pp == o) {
            *pp = o->next;
            break;
        }
}

/* what end e can read, into pid's buf (len); its status, the bytes in *got. 0xFFFFFFFF: nothing yet */
static uint32_t take(struct pinst *in, int e, uint32_t gen, int flags, int pid, uint64_t buf, uint32_t len, uint32_t *got)
{
    *got = 0;
    int st = end_state(in, e, gen);
    if (st == PS_DISCONNECTED)
        return STATUS_PIPE_DISCONNECTED;
    if (!in->q[e]) {
        if (st == PS_CLOSING)
            return STATUS_PIPE_BROKEN;
        if (st == PS_LISTENING)
            return STATUS_PIPE_LISTENING;
        return flags & HF_NOWAIT ? STATUS_PIPE_EMPTY : 0xFFFFFFFFu;
    }
    uint32_t n = 0, status = STATUS_SUCCESS;
    while (in->q[e] && n < len) {
        struct pmsg *x = in->q[e];
        uint32_t k = x->len - x->off < len - n ? x->len - x->off : len - n;
        if (k && poke(pid, buf + n, x->data + x->off, k))
            return STATUS_ACCESS_VIOLATION;
        n += k, x->off += k;
        if (x->off == x->len) {
            if (!(in->q[e] = x->next))
                in->qend[e] = &in->q[e];
            free(x);
            if (flags & HF_MESSAGE)
                break;                  /* (one message a read) */
        } else if (flags & HF_MESSAGE) {
            status = STATUS_BUFFER_OVERFLOW;    /* (the rest of it next time) */
            break;
        }
    }
    if ((flags & HF_MESSAGE) && !len && in->q[e] && in->q[e]->len == in->q[e]->off) {
        struct pmsg *x = in->q[e];      /* (an empty message: taken by an empty read) */
        if (!(in->q[e] = x->next))
            in->qend[e] = &in->q[e];
        free(x);
    }
    *got = n;
    return status;
}

/* reads waiting at end e: answered while there is something (or the end broke) */
static void pump(struct pinst *in, int e)
{
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (o->kind != OP_READ || o->in != in || o->end != e)
            continue;
        uint32_t got, st = take(in, e, o->end == CLIENT ? (uint32_t)o->flags >> 8 : in->gen, o->flags & 0xFF,
                                o->c ? o->c->q.pid : o->pid, o->buf, o->len, &got);
        if (st == 0xFFFFFFFFu)
            break;                      /* (the first waiting still waits: those after it too) */
        op_unlink(o);
        op_answer(o, st, got);
        free(o);
    }
}

/* listens waiting on in: answered (st) */
static void listens_answer(struct pinst *in, uint32_t st)
{
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (o->kind == OP_LISTEN && o->in == in) {
            op_unlink(o);
            op_answer(o, st, 0);
            free(o);
        }
    }
}

/* WaitNamedPipe's waiting for name: answered when an instance is free */
static int inst_free(const struct pipe *p)
{
    for (const struct pinst *in = p->insts; in; in = in->next)
        if (in->state == PS_LISTENING && !in->refs[CLIENT] && !in->server_gone)
            return 1;
    return 0;
}

static void waits_check(void)
{
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (o->kind != OP_WAIT)
            continue;
        struct pipe *p = pipe_find(o->name);
        if (p && inst_free(p)) {
            op_unlink(o);
            op_answer(o, STATUS_SUCCESS, 0);
            free(o);
        }
    }
}

/* the main loop's: WaitNamedPipe's timeouts */
void pipes_tick(void)
{
    uint64_t now = 0;
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (o->kind != OP_WAIT || !o->deadline)
            continue;
        if (!now)
            now = mono();
        if (now >= o->deadline) {
            op_unlink(o);
            op_answer(o, STATUS_IO_TIMEOUT, 0);
            free(o);
        }
    }
}

/* an operation that cannot finish now: kept (a synchronous handle's call stays; else STATUS_PENDING) */
static void op_keep(struct call *c, struct pop *o, int sync, uint64_t event, uint64_t iosb)
{
    if (sync)
        o->c = c;
    else {
        o->pid = c->q.pid, o->tid = c->q.tid, o->iosb = iosb;
        uint64_t p32 = 0;               /* (Wine's wow64: the 64-bit block's Pointer is the program's own 32-bit one,
                                           which async I/O updates itself when it ends: put_iosb) */
        if (iosb && wow_process(c) && !peek(c->q.pid, iosb, &p32, 8) && p32 && p32 < 0x100000000ull)
            o->iosb32 = p32;
        o->h = arg(c, 0), o->apc = arg(c, 2), o->apcctx = arg(c, 3);
        if (event)
            o->event = event_ref(c->q.pid, event);
        if (o->event)                   /* (cleared as the operation starts, as NT's I/O manager does: a reused
                                           event set by an earlier one would say this one is over) */
            event_obj_set(o->event, 0);
        struct handle *h = handle_get(c->q.pid, arg(c, 0), H_PIPE);
        if (h && h->o && (o->fev = obj_get(h->o)))
            event_obj_set(o->fev, 0);   /* (the handle itself waited on: not signaled till this one is done) */
    }
    o->next = 0;
    struct pop **pp = &ops;
    while (*pp)
        pp = &(*pp)->next;
    *pp = o;
    if (!sync) {
        if (!o->iosb32)                 /* (a 32-bit program's: its 64-bit block left as wow64 made it, its Pointer the program's own: written, wow64 copied that
                                           PENDING over the 32-bit block an end NOT had already written: a recv that failed, at random) */
            write_iosb(c->q.pid, iosb, STATUS_PENDING, 0);
        done(c, STATUS_PENDING);
    }
}

/* an overlapped operation done at once: its event set too */
static void done_now(struct call *c, int sync, uint64_t event, uint64_t iosb, uint32_t st, uint64_t info)
{
    write_iosb(c->q.pid, iosb, st, info);
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_PIPE);
    if (h && h->o)
        event_obj_set(h->o, 1);
    if (!sync && event) {
        struct obj *o = event_ref(c->q.pid, event);
        if (o) {
            event_obj_set(o, 1);
            obj_put(o);
        }
    }
    if (!sync && !(st >> 30 == 3)) {    /* (an overlapped one's end, at once: its APC or the port's packet, as
                                           NT's I/O manager; failures at once: the status only) */
        if (arg(c, 2))
            apc_queue(c->q.pid, c->q.tid, arg(c, 2), arg(c, 3), iosb, 0);
        else
            file_port_post_now(c->q.pid, arg(c, 0), arg(c, 3), st, info);
    }
    done(c, st);
}

static struct pinst *inst_of(struct handle *h)
{
    return h->x[1] == ROOT ? 0 : (struct pinst *)(uintptr_t)h->x[0];
}

/* ---- NtCreateNamedPipeFile(handle*, access, oa, iosb, share, disposition, options, type, read mode,
   completion mode, max instances, in quota, out quota, default timeout*) ---- */
void nt_create_named_pipe_file(struct call *c)
{
    char nt[512];
    uint32_t st = read_oa_name(c, arg(c, 2), nt, sizeof nt);
    const char *name = st ? 0 : pipe_name(nt);
    if (!name || !*name || strlen(name) >= sizeof ((struct pipe *)0)->name) {
        done(c, write_iosb(c->q.pid, arg(c, 3), st ? st : STATUS_OBJECT_NAME_INVALID, 0));
        return;
    }
    uint32_t disp = (uint32_t)arg(c, 5), options = (uint32_t)arg(c, 6), max = (uint32_t)arg(c, 10);
    struct pipe *p = pipe_find(name);
    int created = !p;
    if (p && disp == 2 /* FILE_CREATE */) {
        done(c, write_iosb(c->q.pid, arg(c, 3), STATUS_ACCESS_DENIED, 0));
        return;
    }
    if (p && p->max != 0xFFFFFFFFu && p->n >= p->max) {
        done(c, write_iosb(c->q.pid, arg(c, 3), STATUS_INSTANCE_NOT_AVAILABLE, 0));
        return;
    }
    if (!p) {
        if (disp == 1 /* FILE_OPEN */) {
            done(c, write_iosb(c->q.pid, arg(c, 3), STATUS_OBJECT_NAME_NOT_FOUND, 0));
            return;
        }
        if (!(p = calloc(1, sizeof *p))) {
            done(c, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        snprintf(p->name, sizeof p->name, "%s", name);
        p->message = (uint32_t)arg(c, 7) != 0;
        p->max = max ? max : 1;
        p->quota[0] = (uint32_t)arg(c, 11), p->quota[1] = (uint32_t)arg(c, 12);
        int64_t t = 0;
        p->timeout_ns = arg(c, 13) && !peek(c->q.pid, arg(c, 13), &t, 8) && t < 0 ? (uint64_t)-t * 100 : 50000000ull;
        p->next = pipes;
        pipes = p;
    }
    struct pinst *in = calloc(1, sizeof *in);
    struct handle *h;
    uint64_t hv = in ? handle_new(c->q.pid, H_PIPE, &h) : 0;
    if (hv)
        h->o = event_obj_new(1, 1);     /* (its file object's event: signaled, but while an operation runs) */
    if (!hv) {
        free(in);
        if (created) {
            pipes = p->next;
            free(p);
        }
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    in->p = p, in->state = PS_LISTENING, in->refs[SERVER] = 1;
    in->qend[0] = &in->q[0], in->qend[1] = &in->q[1];
    in->next = p->insts;
    p->insts = in;
    p->n++;
    h->x[0] = (uint64_t)(uintptr_t)in, h->x[1] = SERVER;
    h->x[2] = ((options & 0x30) ? HF_SYNC : 0) | ((uint32_t)arg(c, 8) && p->message ? HF_MESSAGE : 0) |
              ((uint32_t)arg(c, 9) ? HF_NOWAIT : 0);
    h->name = strdup(nt);
    h->access = (uint32_t)arg(c, 1);
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    waits_check();
    done(c, write_iosb(c->q.pid, arg(c, 3), STATUS_SUCCESS, created ? 2 /* FILE_CREATED */ : 1));
}

/* NtCreateFile/NtOpenFile of a pipe's name (nt_file.c's): a client end connected to a free instance, or the
   file system's root. 0: not a pipe's name */
int pipe_open(struct call *c, const char *nt, uint32_t options)
{
    const char *name = pipe_name(nt);
    if (!name)
        return 0;
    struct pinst *in = 0;
    uint32_t st = STATUS_SUCCESS;
    if (*name) {
        struct pipe *p = pipe_find(name);
        if (!p)
            st = STATUS_OBJECT_NAME_NOT_FOUND;
        else {
            for (struct pinst *i = p->insts; i && !in; i = i->next)
                if (i->state == PS_LISTENING && !i->refs[CLIENT] && !i->server_gone)
                    in = i;
            if (!in)
                st = STATUS_PIPE_NOT_AVAILABLE;
        }
    }
    struct handle *h;
    uint64_t hv = st ? 0 : handle_new(c->q.pid, H_PIPE, &h);
    if (hv)
        h->o = event_obj_new(1, 1);
    if (!st && !hv)
        st = STATUS_INSUFFICIENT_RESOURCES;
    if (st) {
        done(c, write_iosb(c->q.pid, arg(c, 3), st, 0));
        return 1;
    }
    h->name = strdup(nt);
    h->access = (uint32_t)arg(c, 1);
    h->x[2] = (options & 0x30) ? HF_SYNC : 0;
    if (in) {
        h->x[0] = (uint64_t)(uintptr_t)in, h->x[1] = CLIENT, h->x[3] = in->gen;
        in->refs[CLIENT] = 1;
        in->state = PS_CONNECTED;
    } else
        h->x[1] = ROOT;
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return 1;
    }
    if (in)
        listens_answer(in, STATUS_SUCCESS);     /* (a ConnectNamedPipe waiting: connected) */
    done(c, write_iosb(c->q.pid, arg(c, 3), STATUS_SUCCESS, 1 /* FILE_OPENED */));
    return 1;
}

/* ---- NtReadFile/NtWriteFile(h, event, apc, ctx, iosb, buf, len, offset*, key) on a pipe ---- */
static void pipe_write(struct call *c, struct pinst *in, int e, uint32_t gen, uint64_t buf, uint32_t len, uint32_t *st)
{
    int s = end_state(in, e, gen);
    *st = s == PS_CONNECTED ? STATUS_SUCCESS : s == PS_LISTENING ? STATUS_PIPE_LISTENING
        : s == PS_DISCONNECTED ? STATUS_PIPE_DISCONNECTED : STATUS_PIPE_CLOSING;
    if (*st || (!len && !in->p->message))
        return;
    struct pmsg *x = len <= (1u << 26) ? malloc(sizeof *x + len) : 0;
    if (!x) {
        *st = STATUS_INSUFFICIENT_RESOURCES;
        return;
    }
    if (len && peek(c->q.pid, buf, x->data, len)) {
        free(x);
        *st = STATUS_ACCESS_VIOLATION;
        return;
    }
    x->next = 0, x->len = len, x->off = 0;
    int o = 1 - e;
    *in->qend[o] = x;
    in->qend[o] = &x->next;
    pump(in, o);
}

/* a read at end e, now or kept */
static void read_or_keep(struct call *c, struct handle *h, struct pinst *in, uint64_t buf, uint32_t len, uint64_t event,
                         uint64_t iosb)
{
    int e = (int)h->x[1], sync = (h->x[2] & HF_SYNC) != 0, flags = (int)(h->x[2] & 0xFF);
    uint32_t got, st = 0xFFFFFFFFu;
    int first = 1;
    for (struct pop *o = ops; o && first; o = o->next)  /* (reads already waiting there: in their turn) */
        first = !(o->kind == OP_READ && o->in == in && o->end == e);
    if (first)
        st = take(in, e, (uint32_t)h->x[3], flags, c->q.pid, buf, len, &got);
    if (st != 0xFFFFFFFFu) {
        done_now(c, sync, event, iosb, st, got);
        return;
    }
    struct pop *o = calloc(1, sizeof *o);
    if (!o) {
        done_now(c, sync, event, iosb, STATUS_INSUFFICIENT_RESOURCES, 0);
        return;
    }
    o->kind = OP_READ, o->in = in, o->end = e, o->flags = flags | (int)((uint32_t)h->x[3] << 8);
    o->buf = buf, o->len = len;
    if (!sync && event) {
        struct obj *ev = event_ref(c->q.pid, event);
        if (ev) {
            event_obj_set(ev, 0);       /* (as the I/O starts: reset) */
            obj_put(ev);
        }
    }
    op_keep(c, o, sync, event, iosb);
}

void pipe_rw(struct call *c, struct handle *h, int write)
{
    struct pinst *in = inst_of(h);
    uint64_t event = arg(c, 1), iosb = arg(c, 4), buf = arg(c, 5);
    uint32_t len = (uint32_t)arg(c, 6);
    int sync = (h->x[2] & HF_SYNC) != 0;
    if (!in) {
        done(c, write_iosb(c->q.pid, iosb, STATUS_INVALID_DEVICE_REQUEST, 0));
        return;
    }
    if (write) {
        uint32_t st;
        pipe_write(c, in, (int)h->x[1], (uint32_t)h->x[3], buf, len, &st);
        done_now(c, sync, event, iosb, st, st ? 0 : len);
        return;
    }
    read_or_keep(c, h, in, buf, len, event, iosb);
}

/* ---- NtFsControlFile(h, event, apc, ctx, iosb, code, in, inlen, out, outlen) ---- */
void nt_fs_control_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_PIPE);
    uint32_t code = (uint32_t)arg(c, 5), inlen = (uint32_t)arg(c, 7), outlen = (uint32_t)arg(c, 9);
    uint64_t event = arg(c, 1), iosb = arg(c, 4), ib = arg(c, 6), ob = arg(c, 8);
    if (!h && code == 0x900A8 && handle_get(c->q.pid, arg(c, 0), -1)) {    /* FSCTL_GET_REPARSE_POINT: (none here) */
        done(c, 0xC0000275u);           /* STATUS_NOT_A_REPARSE_POINT */
        return;
    }
    if (!h && code == 0x9009C && handle_get(c->q.pid, arg(c, 0), -1)) {    /* FSCTL_GET_OBJECT_ID: none (as NTFS for a
                                           file never given one; putty32, mpg123x86 and python32 ask, the caller not traced) */
        done(c, 0xC0000034u);           /* STATUS_OBJECT_NAME_NOT_FOUND */
        return;
    }
    if (!h) {
        if (handle_get(c->q.pid, arg(c, 0), -1))
            fprintf(stderr, "not: NtFsControlFile %#x on a file: not implemented\n", code);
        done(c, handle_get(c->q.pid, arg(c, 0), -1) ? STATUS_INVALID_DEVICE_REQUEST : STATUS_INVALID_HANDLE);
        return;
    }
    struct pinst *in = inst_of(h);
    int e = (int)h->x[1], sync = (h->x[2] & HF_SYNC) != 0;
    uint32_t gen = (uint32_t)h->x[3];
    switch (code) {
    case FSCTL_PIPE_WAIT: {             /* FILE_PIPE_WAIT_FOR_BUFFER: Timeout, NameLength, TimeoutSpecified, Name (at 14) */
        uint8_t w[14];
        uint16_t wn[256];
        char name[256];
        if (e != ROOT || inlen < 14 || peek(c->q.pid, ib, w, 14)) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        uint32_t nl = *(uint32_t *)(w + 8) / 2;
        if (nl >= 256 || 14 + 2 * nl > inlen || peek(c->q.pid, ib + 14, wn, 2 * nl)) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        for (uint32_t i = 0; i < nl; i++)
            name[i] = wn[i] < 0x80 ? (char)wn[i] : '?';
        name[nl] = 0;
        struct pipe *p = pipe_find(name);
        if (!p) {
            done_now(c, sync, event, iosb, STATUS_OBJECT_NAME_NOT_FOUND, 0);
            return;
        }
        if (inst_free(p)) {
            done_now(c, sync, event, iosb, STATUS_SUCCESS, 0);
            return;
        }
        struct pop *o = calloc(1, sizeof *o);
        if (!o) {
            done_now(c, sync, event, iosb, STATUS_INSUFFICIENT_RESOURCES, 0);
            return;
        }
        int64_t t = *(int64_t *)w;
        o->kind = OP_WAIT;
        snprintf(o->name, sizeof o->name, "%s", name);
        if (!w[12])
            o->deadline = mono() + p->timeout_ns;
        else if ((uint64_t)t != 0x8000000000000000ull)
            o->deadline = mono() + (t < 0 ? (uint64_t)-t * 100 : 0);
        op_keep(c, o, sync, event, iosb);
        return;
    }
    case FSCTL_PIPE_LISTEN:             /* ConnectNamedPipe */
        if (!in || e != SERVER) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (in->state == PS_CONNECTED || in->state == PS_CLOSING) {
            done_now(c, sync, event, iosb, in->state == PS_CONNECTED ? STATUS_PIPE_CONNECTED : STATUS_PIPE_CLOSING, 0);
            return;
        }
        if (in->state == PS_DISCONNECTED) {
            in->state = PS_LISTENING;
            waits_check();
        }
        if (h->x[2] & HF_NOWAIT) {
            done_now(c, sync, event, iosb, STATUS_PIPE_LISTENING, 0);
            return;
        }
        {
            struct pop *o = calloc(1, sizeof *o);
            if (!o) {
                done_now(c, sync, event, iosb, STATUS_INSUFFICIENT_RESOURCES, 0);
                return;
            }
            o->kind = OP_LISTEN, o->in = in, o->end = SERVER;
            op_keep(c, o, sync, event, iosb);
        }
        return;
    case FSCTL_PIPE_DISCONNECT:
        if (!in || e != SERVER) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (in->state == PS_LISTENING || in->state == PS_DISCONNECTED) {
            in->state = PS_DISCONNECTED;
            listens_answer(in, STATUS_PIPE_DISCONNECTED);
            done_now(c, sync, event, iosb, STATUS_SUCCESS, 0);
            return;
        }
        in->stale += in->refs[CLIENT];  /* (its client's handles: cut off) */
        in->refs[CLIENT] = 0;
        in->gen++;
        in->state = PS_DISCONNECTED;
        q_clear(in, 0);
        q_clear(in, 1);
        for (struct pop *o = ops, *nx; o; o = nx) {     /* (reads waiting at either end: ended) */
            nx = o->next;
            if (o->kind == OP_READ && o->in == in) {
                op_unlink(o);
                op_answer(o, o->end == CLIENT ? STATUS_PIPE_DISCONNECTED : STATUS_PIPE_DISCONNECTED, 0);
                free(o);
            }
        }
        done_now(c, sync, event, iosb, STATUS_SUCCESS, 0);
        return;
    case FSCTL_PIPE_PEEK: {             /* FILE_PIPE_PEEK_BUFFER: state, available, messages, message length, data */
        if (!in) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (outlen < 16) {
            done_now(c, sync, event, iosb, STATUS_BUFFER_TOO_SMALL, 0);
            return;
        }
        int s = end_state(in, e, gen);
        uint32_t msgs, first, avail = (uint32_t)data_bytes(in, e, &msgs, &first);
        if (!avail && (s == PS_CLOSING || s == PS_DISCONNECTED)) {
            done_now(c, sync, event, iosb, s == PS_CLOSING ? STATUS_PIPE_BROKEN : STATUS_PIPE_DISCONNECTED, 0);
            return;
        }
        uint32_t hdr[4] = { (uint32_t)s, avail, in->p->message ? msgs : 0, in->p->message ? first : 0 };
        uint32_t room = outlen - 16, want = in->p->message ? first : avail, n = 0;
        uint8_t *b = malloc(16 + (want < room ? want : room) + 1);
        if (!b) {
            done_now(c, sync, event, iosb, STATUS_INSUFFICIENT_RESOURCES, 0);
            return;
        }
        memcpy(b, hdr, 16);
        for (struct pmsg *x = in->q[e]; x && n < room && n < want; x = x->next) {
            uint32_t k = x->len - x->off;
            if (k > room - n)
                k = room - n;
            if (k > want - n)
                k = want - n;
            memcpy(b + 16 + n, x->data + x->off, k);
            n += k;
        }
        int bad = poke(c->q.pid, ob, b, 16 + n);
        free(b);
        done_now(c, sync, event, iosb, bad ? STATUS_ACCESS_VIOLATION : n < want ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS,
                 16 + n);
        return;
    }
    case FSCTL_PIPE_TRANSCEIVE: {       /* TransactNamedPipe: a message written, the answer read */
        if (!in) {
            done_now(c, sync, event, iosb, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (in->q[e]) {                 /* (something unread already: as Windows) */
            done_now(c, sync, event, iosb, STATUS_INVALID_PIPE_STATE, 0);
            return;
        }
        uint32_t st;
        pipe_write(c, in, e, gen, ib, inlen, &st);
        if (st) {
            done_now(c, sync, event, iosb, st, 0);
            return;
        }
        read_or_keep(c, h, in, ob, outlen, event, iosb);
        return;
    }
    case FSCTL_PIPE_IMPERSONATE:
        done_now(c, sync, event, iosb, STATUS_SUCCESS, 0);
        return;
    }
    fprintf(stderr, "not: NtFsControlFile %#x on a pipe: not implemented\n", code);
    done_now(c, sync, event, iosb, STATUS_INVALID_DEVICE_REQUEST, 0);
}

/* ---- NtQueryInformationFile, NtSetInformationFile, NtQueryVolumeInformationFile (h, iosb, buf, len, class)
   on a pipe: 0 not one of these classes (the caller's answer) ---- */
int pipe_query_info(struct call *c, struct handle *h)
{
    struct pinst *in = inst_of(h);
    uint64_t iosb = arg(c, 1), buf = arg(c, 2);
    uint32_t len = (uint32_t)arg(c, 3), cls = (uint32_t)arg(c, 4);
    int e = (int)h->x[1];
    if (cls == 0x10) {                  /* FileModeInformation: FILE_SYNCHRONOUS_IO_NONALERT (0x20) for a synchronous
                                           handle (libuv's uv_pipe_open asks: a child's stdio, 0195) */
        uint32_t m = (h->x[2] & HF_SYNC) ? 0x20u : 0;
        done(c, len < 4 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, &m, 4) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 4));
        return 1;
    }
    if (cls == 8) {                     /* FileAccessInformation: the access the handle was granted (libuv, 0195) */
        uint32_t a = h->access ? h->access : 0x1F01FF;
        done(c, len < 4 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, &a, 4) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 4));
        return 1;
    }
    if (cls == 23) {                    /* FilePipeInformation: ReadMode, CompletionMode */
        uint32_t b[2] = { (h->x[2] & HF_MESSAGE) ? 1u : 0, (h->x[2] & HF_NOWAIT) ? 1u : 0 };
        done(c, len < 8 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, b, 8) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 8));
        return 1;
    }
    if (cls == 24 && in) {              /* FilePipeLocalInformation */
        struct pipe *p = in->p;
        uint32_t b[10] = { (uint32_t)p->message, 2 /* FULL_DUPLEX */, p->max, p->n, p->quota[0],
                           (uint32_t)data_bytes(in, e, 0, 0), p->quota[1], p->quota[1] ? p->quota[1] : 4096,
                           (uint32_t)end_state(in, e, (uint32_t)h->x[3]), e == SERVER ? 1u : 0 };
        done(c, len < 40 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, b, 40) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 40));
        return 1;
    }
    if (cls == 14) {                    /* FilePositionInformation: a pipe's is 0, as NT's npfs */
        uint64_t z = 0;
        done(c, len < 8 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, &z, 8) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 8));
        return 1;
    }
    if (cls == 9) {                     /* FileNameInformation: its name in the pipe file system, "\\NAME" (Crashpad's
                                           handler asks it of its first pipe); anonymous ones' too, as NT's */
        const char *n = h->name ? h->name : "", *t = n;
        for (const char *q = n; *q; q++)    /* (the part after \Device\NamedPipe or \??\pipe) */
            if (*q == '\\' && (!strncasecmp(q + 1, "NamedPipe\\", 10) || !strncasecmp(q + 1, "pipe\\", 5)))
                t = q + (q[1] == 'N' || q[1] == 'n' ? 10 : 5);
        uint16_t w[260];
        size_t nw = to_utf16(t, w, 259);
        uint32_t bytes = (uint32_t)(2 * nw), have = len >= 4 ? len - 4 : 0, put = bytes < have ? bytes : have & ~1u;
        uint8_t o[4 + 520];
        memcpy(o, &bytes, 4);
        memcpy(o + 4, w, put);
        done(c, len < 4 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, o, 4 + put) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, put < bytes ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, 4 + put));
        return 1;
    }
    if (cls == 5) {                     /* FileStandardInformation: what there is to read as its size */
        uint64_t b[3] = { 0, in ? (uint64_t)data_bytes(in, e, 0, 0) : 0, 1 };
        b[0] = b[1];
        done(c, len < 24 ? STATUS_INFO_LENGTH_MISMATCH : poke(c->q.pid, buf, b, 24) ? STATUS_ACCESS_VIOLATION
                : write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 24));
        return 1;
    }
    return 0;
}

int pipe_set_info(struct call *c, struct handle *h)
{
    uint64_t iosb = arg(c, 1), buf = arg(c, 2);
    uint32_t len = (uint32_t)arg(c, 3), cls = (uint32_t)arg(c, 4), b[2];
    struct pinst *in = inst_of(h);
    if (cls == 0x1e) {                          /* FileCompletionInformation {port, key}: bound (nt_dirwatch.c keeps it;
                                                   libuv's pipes to a child, Node: 0195) */
        uint64_t pk[2];
        if (len < 16 || peek(c->q.pid, arg(c, 2), pk, 16)) {
            done(c, len < 16 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
            return 1;
        }
        uint32_t st = file_bind_port(c->q.pid, arg(c, 0), pk[0], pk[1]);
        done(c, write_iosb(c->q.pid, iosb, st, 0));
        return 1;
    }
    if (cls == 41) {                            /* FileIoCompletionNotificationInformation {Flags}
                                                   (SetFileCompletionNotificationModes; libuv's pipes, Neovim's):
                                                   FILE_SKIP_SET_EVENT_ON_HANDLE (2) taken, NOT signals no pipe handle
                                                   on completion; FILE_SKIP_COMPLETION_PORT_ON_SUCCESS (1) kept with the
                                                   port binding: an at-once success then queues no packet (libuv
                                                   requires both) */
        uint32_t fl;
        if (len < 4 || peek(c->q.pid, buf, &fl, 4)) {
            done(c, len < 4 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
            return 1;
        }
        done(c, write_iosb(c->q.pid, iosb, fl & ~3u ? STATUS_INVALID_PARAMETER : file_port_modes(c->q.pid, arg(c, 0), fl), 0));
        return 1;
    }
    if (cls == 14) {                            /* FilePositionInformation: a pipe has none; taken (as NT's I/O manager) */
        done(c, write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 0));
        return 1;
    }
    if (cls != 23)
        return 0;
    if (len < 8 || peek(c->q.pid, buf, b, 8)) {
        done(c, len < 8 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
        return 1;
    }
    if (b[0] && in && !in->p->message) {        /* (message reads of a byte pipe: no) */
        done(c, write_iosb(c->q.pid, iosb, STATUS_INVALID_PARAMETER, 0));
        return 1;
    }
    h->x[2] = (h->x[2] & HF_SYNC) | (b[0] ? HF_MESSAGE : 0) | (b[1] ? HF_NOWAIT : 0);
    done(c, write_iosb(c->q.pid, iosb, STATUS_SUCCESS, 0));
    return 1;
}

/* ---- handles: duplicated, closed ---- */
void pipe_handle_dup(struct handle *h)
{
    struct pinst *in = inst_of(h);
    if (!in)
        return;
    int e = (int)h->x[1];
    if (e == CLIENT && (uint32_t)h->x[3] != in->gen)
        in->stale++;
    else
        in->refs[e]++;
}

void pipe_handle_close(struct handle *h)
{
    struct pinst *in = inst_of(h);
    if (!in)
        return;
    int e = (int)h->x[1];
    if (e == CLIENT && (uint32_t)h->x[3] != in->gen) {
        in->stale--;
        inst_maybe_free(in);
        return;
    }
    if (--in->refs[e] > 0)
        return;
    if (e == CLIENT) {                  /* (its client gone: the server reads what is left, then broken) */
        if (in->state == PS_CONNECTED)
            in->state = PS_CLOSING;
        for (struct pop *o = ops, *nx; o; o = nx) {
            nx = o->next;
            if (o->kind == OP_READ && o->in == in && o->end == SERVER && !in->q[SERVER]) {
                op_unlink(o);
                op_answer(o, STATUS_PIPE_BROKEN, 0);
                free(o);
            }
        }
    } else {                            /* (the server's last handle: the instance goes; its client broken) */
        in->server_gone = 1;
        listens_answer(in, STATUS_PIPE_BROKEN);
        for (struct pop *o = ops, *nx; o; o = nx) {
            nx = o->next;
            if (o->kind == OP_READ && o->in == in) {
                op_unlink(o);
                op_answer(o, STATUS_PIPE_BROKEN, 0);
                free(o);
            }
        }
    }
    inst_maybe_free(in);
}

/* a call gone with its thread (not.c's RULSW_GONE): 1 if it was a pipe's (freed) */
int pipes_gone(uint64_t tag)
{
    for (struct pop *o = ops; o; o = o->next)
        if (o->c && o->c->q.tag == tag) {
            struct pinst *in = o->in;
            op_unlink(o);
            unask(o->c);
            thread_forget(o->c);
            free(o->c);
            if (o->event)
                obj_put(o->event);
            free(o);
            if (in)
                inst_maybe_free(in);
            return 1;
        }
    return 0;
}

/* NtCancelIoFile: the handle's end's overlapped operations of the process, answered STATUS_CANCELLED */
int pipe_cancel(int pid, struct handle *h)
{
    struct pinst *in = inst_of(h);
    int n = 0;
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (!o->c && o->pid == pid && o->in == in && in && o->end == (int)h->x[1]) {
            op_unlink(o);
            op_answer(o, 0xC0000120u /* STATUS_CANCELLED */, 0);
            free(o);
            n++;
        }
    }
    if (n)
        inst_maybe_free(in);
    return n;
}

/* a process gone: its overlapped operations dropped (its handles close by handle_free) */
void pipes_process_gone(int pid)
{
    for (struct pop *o = ops, *nx; o; o = nx) {
        nx = o->next;
        if (!o->c && o->pid == pid) {
            struct pinst *in = o->in;
            op_unlink(o);
            if (o->event)
                obj_put(o->event);
            if (o->fev)
                obj_put(o->fev);
            free(o);
            if (in)
                inst_maybe_free(in);
        }
    }
}
