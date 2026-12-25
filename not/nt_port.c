/* NOT: LPC ports (ticket 0084, M4): NtCreatePort, NtConnectPort, NtListenPort, NtAcceptConnectPort,
   NtCompleteConnectPort, NtRequestPort, NtRequestWaitReplyPort, NtReplyPort, NtReplyWaitReceivePort(Ex), as NT's
   kernel keeps them, for lsass (its \SeLsaCommandPort, its RPC's) and the services after it. CSR's
   \Windows\ApiPort stays nt_csr.c's (NOT answers it itself: its handles carry no port here).

   A server's connection port has a name and one queue: what its clients send (requests, datagrams), their
   connection requests, their ports' closing. Each accepted connection is two communication ports, the server's
   (its PortContext: given with each message of that client) and the client's. A request waits in its client's
   call until a reply names its MessageId; a server's receive waits in its call until its queue has a message.
   Messages are copied whole (the PORT_MESSAGE, TotalLength bytes); no port sections (views: none).

   A 32-bit caller's (WoW64, 0219: NtWow64Call, nt_csr.c) the same: its messages kept in x64's layout here, read and
   written in i386's (a header of 0x18: ClientId 8, MessageId 0x10, ClientViewSize 0x14), its handles and contexts 4
   bytes; either end may be either.

   NOT itself is the security reference monitor's end: \SeRmCommandPort accepts lsass at once and answers its
   logon session calls (success); \SeLsaInitEvent is there for lsass to set. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "not.h"

#define STATUS_PORT_CONNECTION_REFUSED 0xC0000041u
#define STATUS_PORT_DISCONNECTED 0xC0000037u
#define STATUS_INVALID_PORT_HANDLE 0xC0000042u
#define STATUS_REPLY_MESSAGE_MISMATCH 0xC000021Fu
#define STATUS_OBJECT_NAME_COLLISION_ 0xC0000035u
#define STATUS_TIMEOUT_ 0x00000102u

enum { LPC_REQUEST = 1, LPC_REPLY, LPC_DATAGRAM, LPC_LOST_REPLY, LPC_PORT_CLOSED, LPC_CLIENT_DIED, LPC_EXCEPTION,
       LPC_DEBUG_EVENT, LPC_ERROR_EVENT, LPC_CONNECTION_REQUEST };
#define HDR 0x28                        /* PORT_MESSAGE (x64): DataLength 0, TotalLength 2, Type 4, DataInfoOffset 6,
                                           ClientId 8 (process, thread), MessageId 0x18, ClientViewSize 0x20 */
#define MAXMSG 0x1000

enum { P_CONN, P_SERVER, P_CLIENT };
struct lmsg {
    struct lmsg *next;
    struct lport *from;                 /* (the client's port; a connection request's: the one it will be) */
    uint32_t len;
    uint8_t data[];
};
struct lport {
    struct lport *next;
    int kind, handles, held, pid;       /* held: messages and waits naming it */
    int internal;                       /* NOT's own server (the reference monitor's) */
    char name[256];                     /* (P_CONN) */
    uint32_t maxmsg, maxinfo;
    struct lport *conn, *peer;          /* (comm ports: the server's connection port, the other end) */
    uint64_t ctx;                       /* (P_SERVER: its PortContext) */
    struct lmsg *q, **qend;             /* (P_CONN: what its server receives) */
    /* a client's port before the server's answer: its NtConnectPort's call, the request's id */
    struct call *connecting;
    uint32_t conn_id;
    uint8_t info[256];                  /* (the connection information, as the server leaves it) */
    uint32_t info_len;
    int refused, accepted;
};
static struct lport *ports;

/* a call waiting: a client for its reply, a server for a message, a thread for a completion packet */
enum { W_REPLY, W_RECV, W_IOCP };
struct lwait {
    struct lwait *next;
    int kind;
    struct call *c;
    struct lport *p;                    /* (W_REPLY: the client's port; W_RECV: the connection port) */
    uint32_t id;                        /* (W_REPLY: the request's MessageId) */
    uint64_t buf, ctxp;                 /* the reply's or the message's buffer; W_RECV: where its context goes */
    uint64_t deadline;                  /* (W_RECV: CLOCK_MONOTONIC ns; 0 none) */
    int listen;                         /* (W_RECV: NtListenPort's, connection requests only) */
    struct iocp *q;                     /* (W_IOCP: the port; buf the key's, ctxp the context's, iosbp the status') */
    uint64_t iosbp;
};
static struct lwait *lwaits;
static uint32_t next_id = 1;

static uint64_t mono(void)
{
    return not_mono();
}

static void lp_put(struct lport *p);

static void msg_free(struct lmsg *m)
{
    if (m->from) {
        m->from->held--;
        lp_put(m->from);
    }
    free(m);
}

/* a port no handle, message or wait names any more: gone */
static void lp_put(struct lport *p)
{
    if (p->handles > 0 || p->held > 0 || p->internal)
        return;
    if (p->peer && p->peer->peer == p)
        p->peer->peer = 0;
    while (p->q) {
        struct lmsg *m = p->q;
        p->q = m->next;
        msg_free(m);
    }
    for (struct lport **pp = &ports; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    if (p->conn && p->conn != p) {
        p->conn->held--;
        lp_put(p->conn);
    }
    free(p);
}

static struct lport *lp_new(int kind, int pid)
{
    struct lport *p = calloc(1, sizeof *p);
    if (!p)
        return 0;
    p->kind = kind;
    p->pid = pid;
    p->qend = &p->q;
    p->maxmsg = MAXMSG;
    p->next = ports;
    ports = p;
    return p;
}

static struct lport *port_named(const char *name)
{
    for (struct lport *p = ports; p; p = p->next)
        if (p->kind == P_CONN && p->name[0] && !strcasecmp(p->name, name))
            return p;
    return 0;
}

/* the general port a handle names (0: none, or CSR's) */
static struct lport *port_of(struct call *c, uint64_t h)
{
    struct handle *x = handle_get(c->q.pid, h, H_PORT);
    return x ? (struct lport *)(uintptr_t)x->x[0] : 0;
}

int port_handle_is_lpc(int pid, uint64_t h)
{
    struct handle *x = handle_get(pid, h, H_PORT);
    return x && x->x[0];
}

static uint64_t handle_for(struct call *c, struct lport *p)
{
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_PORT, &h);
    if (!hv)
        return 0;
    h->x[0] = (uint64_t)(uintptr_t)p;
    h->name = p->name[0] ? strdup(p->name) : 0;
    p->handles++;
    return hv;
}

#define HDR32 0x18                      /* (i386's PORT_MESSAGE) */

/* a handle, a context or a pointer-sized count out: the caller's size */
static int put_ptr(struct call *c, uint64_t at, uint64_t v)
{
    if (c->wow) {
        uint32_t v32 = (uint32_t)v;
        return poke(c->q.pid, at, &v32, 4);
    }
    return poke(c->q.pid, at, &v, 8);
}

/* a message (x64's layout, len bytes) out to the caller, in its layout */
static int msg_write(struct call *c, uint64_t at, const uint8_t *m, uint32_t len)
{
    if (!c->wow)
        return poke(c->q.pid, at, m, len);
    uint8_t n[MAXMSG];
    if (len < HDR)
        return 1;
    memcpy(n, m, 8);                    /* (the lengths, Type, DataInfoOffset) */
    *(uint16_t *)(n + 2) = (uint16_t)(len - (HDR - HDR32));
    if (*(uint16_t *)(n + 6))
        *(uint16_t *)(n + 6) = (uint16_t)(*(uint16_t *)(n + 6) - (HDR - HDR32));
    *(uint32_t *)(n + 8) = (uint32_t)*(const uint64_t *)(m + 8);
    *(uint32_t *)(n + 0xC) = (uint32_t)*(const uint64_t *)(m + 0x10);
    *(uint32_t *)(n + 0x10) = *(const uint32_t *)(m + 0x18);
    *(uint32_t *)(n + 0x14) = (uint32_t)*(const uint64_t *)(m + 0x20);
    memcpy(n + HDR32, m + HDR, len - HDR);
    return poke(c->q.pid, at, n, len - (HDR - HDR32));
}

/* a 32-bit caller's PORT_MESSAGE, widened to x64's; its length (0: bad) */
static uint32_t msg_read32(struct call *c, uint64_t at, uint8_t *m)
{
    uint8_t h[HDR32];
    if (!at || peek(c->q.pid, at, h, HDR32))
        return 0;
    uint32_t total = *(uint16_t *)(h + 2), data = *(uint16_t *)h;
    if (total < HDR32)
        total = HDR32 + data;
    if (total + (HDR - HDR32) > MAXMSG || data > total - HDR32 ||
        (total > HDR32 && peek(c->q.pid, at + HDR32, m + HDR, total - HDR32)))
        return 0;
    memcpy(m, h, 8);
    *(uint16_t *)(m + 2) = (uint16_t)(total + (HDR - HDR32));
    if (*(uint16_t *)(h + 6))
        *(uint16_t *)(m + 6) = (uint16_t)(*(uint16_t *)(h + 6) + (HDR - HDR32));
    *(uint64_t *)(m + 8) = *(uint32_t *)(h + 8);
    *(uint64_t *)(m + 0x10) = *(uint32_t *)(h + 0xC);
    *(uint32_t *)(m + 0x18) = *(uint32_t *)(h + 0x10);
    *(uint32_t *)(m + 0x1C) = 0;
    *(uint64_t *)(m + 0x20) = *(uint32_t *)(h + 0x14);
    return total + (HDR - HDR32);
}

/* the caller's PORT_MESSAGE (header and data), checked; its length (0: bad) */
static uint32_t msg_read(struct call *c, uint64_t at, uint8_t *m)
{
    if (c->wow)
        return msg_read32(c, at, m);
    if (!at || peek(c->q.pid, at, m, HDR))
        return 0;
    uint32_t total = *(uint16_t *)(m + 2), data = *(uint16_t *)m;
    if (total < HDR)
        total = HDR + data;
    if (total > MAXMSG || data > total - HDR || (total > HDR && peek(c->q.pid, at + HDR, m + HDR, total - HDR)))
        return 0;
    return total;
}

static void msg_stamp(struct call *c, uint8_t *m, int type, uint32_t id)
{
    *(uint16_t *)(m + 4) = (uint16_t)type;
    *(uint64_t *)(m + 8) = NT_ID(c->q.pid);
    *(uint64_t *)(m + 0x10) = NT_ID(c->q.tid);
    *(uint32_t *)(m + 0x18) = id;
}

/* ---- the queue: a message in, a waiting receiver answered ---- */

static int deliver(struct lwait *w, struct lmsg *m)
{
    uint64_t ctx = 0;
    uint32_t type = *(uint16_t *)(m->data + 4);
    if (type != LPC_CONNECTION_REQUEST && m->from && m->from->peer)
        ctx = m->from->peer->ctx;       /* (the server's port for that client: its context) */
    struct call *c = w->c;
    if (msg_write(c, w->buf, m->data, m->len) || (w->ctxp && put_ptr(c, w->ctxp, ctx))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return 0;
    }
    done(c, STATUS_SUCCESS);
    return 1;
}

static void unlink_wait(struct lwait *w)
{
    for (struct lwait **pp = &lwaits; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
}

static void iocp_put(struct iocp *q);

static void wait_free(struct lwait *w)
{
    unlink_wait(w);
    if (w->q)
        iocp_put(w->q);
    struct lport *p = w->p;
    free(w);
    if (p) {
        p->held--;
        lp_put(p);
    }
}

/* a message onto a connection port's queue (or to a server waiting for one) */
static void enqueue(struct lport *conn, struct lport *from, const uint8_t *data, uint32_t len)
{
    struct lmsg *m = malloc(sizeof *m + len);
    if (!m)
        return;
    m->next = 0;
    m->from = from;
    m->len = len;
    memcpy(m->data, data, len);
    if (from)
        from->held++;
    for (struct lwait *w = lwaits; w; w = w->next)
        if (w->kind == W_RECV && w->p == conn &&
            (!w->listen || *(const uint16_t *)(data + 4) == LPC_CONNECTION_REQUEST)) {
            int ok = deliver(w, m);
            wait_free(w);
            if (ok) {
                msg_free(m);
                return;
            }
            break;
        }
    *conn->qend = m;
    conn->qend = &m->next;
}

/* ---- NtCreatePort(handle*, oa, max connection info, max message, max pool), NtCreateWaitablePort ---- */

void nt_create_port(struct call *c)
{
    char name[256];
    uint32_t st = read_oa_name(c, arg(c, 1), name, sizeof name);
    if (st) {
        done(c, st);
        return;
    }
    if (name[0] && port_named(name)) {
        done(c, STATUS_OBJECT_NAME_COLLISION_);
        return;
    }
    struct lport *p = lp_new(P_CONN, c->q.pid);
    if (!p) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    snprintf(p->name, sizeof p->name, "%s", name);
    p->maxinfo = (uint32_t)arg(c, 2);
    uint32_t mm = (uint32_t)arg(c, 3);
    if (mm && c->wow)                   /* (i386's lengths: its header 0x10 shorter) */
        mm += HDR - HDR32;
    p->maxmsg = mm && mm < MAXMSG ? mm : MAXMSG;
    uint64_t hv = handle_for(c, p);
    if (!hv || put_ptr(c, arg(c, 0), hv)) {
        if (hv)
            handle_free(c->q.pid, hv);
        else
            lp_put(p);
        done(c, hv ? STATUS_ACCESS_VIOLATION : STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    if (verbose)
        fprintf(stderr, "not:   port %s made\n", name[0] ? name : "(unnamed)");
    done(c, STATUS_SUCCESS);
}

/* ---- NtConnectPort(handle*, name, qos, client view, server view, max message*, info, info length*);
   NtSecureConnectPort: a server SID after the client view ---- */

static int a_(struct call *c, int i) { return i < 4 ? i : i + (int)c->v[0]; }

static void connect_answer(struct lport *cp, uint32_t st);

static void internal_accept(struct lport *cp);

void lpc_connect(struct call *c, const char *name, int secure)
{
    c->v[0] = (uint64_t)secure;
    struct lport *conn = port_named(name);
    if (!conn) {
        if (verbose)
            fprintf(stderr, "not: connect to port %s: none\n", name);
        done(c, STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    uint64_t info = arg(c, a_(c, 6)), infolenp = arg(c, a_(c, 7));
    uint32_t infolen = 0;
    if (info && infolenp && peek(c->q.pid, infolenp, &infolen, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (!info)
        infolen = 0;
    if (infolen > sizeof ((struct lport *)0)->info || (conn->maxinfo && infolen > conn->maxinfo && !conn->internal)) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    struct lport *cp = lp_new(P_CLIENT, c->q.pid);
    if (!cp) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    cp->conn = conn;
    conn->held++;
    cp->maxmsg = conn->maxmsg;
    cp->info_len = infolen;
    if (infolen && peek(c->q.pid, info, cp->info, infolen)) {
        lp_put(cp);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    cp->connecting = c;
    cp->conn_id = next_id++;
    cp->held++;                         /* (the call's: until it is answered) */
    if (conn->internal) {
        internal_accept(cp);
        return;
    }
    uint8_t m[HDR + 256] = { 0 };
    *(uint16_t *)m = (uint16_t)infolen;
    *(uint16_t *)(m + 2) = (uint16_t)(HDR + infolen);
    msg_stamp(c, m, LPC_CONNECTION_REQUEST, cp->conn_id);
    *(uint64_t *)(m + 0x20) = 0;
    memcpy(m + HDR, cp->info, infolen);
    enqueue(conn, cp, m, HDR + infolen);
}

/* the server's answer (NtCompleteConnectPort, a refusal, its port gone): the client's NtConnectPort answered */
static void connect_answer(struct lport *cp, uint32_t st)
{
    struct call *c = cp->connecting;
    if (!c)
        return;
    cp->connecting = 0;
    cp->held--;
    if (st == STATUS_SUCCESS) {
        uint64_t info = arg(c, a_(c, 6)), infolenp = arg(c, a_(c, 7)), mm = arg(c, a_(c, 5));
        uint64_t hv = handle_for(c, cp);
        uint32_t maxmsg = cp->maxmsg - (c->wow ? HDR - HDR32 : 0);
        if (!hv)
            st = STATUS_INSUFFICIENT_RESOURCES;
        else if (put_ptr(c, arg(c, 0), hv) || (info && cp->info_len && poke(c->q.pid, info, cp->info, cp->info_len)) ||
                 (infolenp && poke(c->q.pid, infolenp, &cp->info_len, 4)) || (mm && poke(c->q.pid, mm, &maxmsg, 4))) {
            handle_free(c->q.pid, hv);
            st = STATUS_ACCESS_VIOLATION;
        }
    }
    done(c, st);
    if (st != STATUS_SUCCESS)
        lp_put(cp);
}

void nt_connect_port_lpc(struct call *c, const char *name) { lpc_connect(c, name, 0); }

/* ---- NtListenPort(port, message*): the next connection request (others wait their turn) ---- */

static void receive(struct call *c, struct lport *conn, uint64_t buf, uint64_t ctxp, uint64_t deadline, int listen);

void nt_listen_port(struct call *c)
{
    struct lport *p = port_of(c, arg(c, 0));
    if (!p || p->kind != P_CONN) {
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    receive(c, p, arg(c, 1), 0, 0, 1);
}

/* ---- NtAcceptConnectPort(handle*, context, the request, accept, server view, client view) ---- */

static struct lport *pending_of(uint32_t id)
{
    for (struct lport *p = ports; p; p = p->next)
        if (p->kind == P_CLIENT && p->connecting && p->conn_id == id)
            return p;
    return 0;
}

void nt_accept_connect_port(struct call *c)
{
    uint8_t m[MAXMSG];
    uint32_t len = msg_read(c, arg(c, 2), m);
    struct lport *cp = len ? pending_of(*(uint32_t *)(m + 0x18)) : 0;
    if (!cp || cp->accepted) {
        done(c, len ? STATUS_REPLY_MESSAGE_MISMATCH : STATUS_ACCESS_VIOLATION);
        return;
    }
    uint32_t dl = *(uint16_t *)m;      /* (the connection information, as the server leaves it) */
    if (dl <= sizeof cp->info) {
        memcpy(cp->info, m + HDR, dl);
        if (dl < cp->info_len)
            cp->info_len = dl;
    }
    if (!(arg(c, 3) & 0xFF)) {
        connect_answer(cp, STATUS_PORT_CONNECTION_REFUSED);
        if (arg(c, 0))
            put_ptr(c, arg(c, 0), 0);
        done(c, STATUS_SUCCESS);
        return;
    }
    struct lport *sp = lp_new(P_SERVER, c->q.pid);
    uint64_t hv = sp ? handle_for(c, sp) : 0;
    if (!hv) {
        if (sp)
            lp_put(sp);
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    sp->conn = cp->conn;
    cp->conn->held++;
    sp->ctx = arg(c, 1);
    sp->maxmsg = cp->maxmsg;
    sp->peer = cp;
    cp->peer = sp;
    cp->accepted = 1;
    if (arg(c, 0) && put_ptr(c, arg(c, 0), hv)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (!arg(c, 0))                     /* (no handle wanted: completed at once) */
        connect_answer(cp, STATUS_SUCCESS);
    done(c, STATUS_SUCCESS);
}

/* ---- NtCompleteConnectPort(server's port): its client's connect answered ---- */

void nt_complete_connect_port(struct call *c)
{
    struct lport *sp = port_of(c, arg(c, 0));
    if (!sp || sp->kind != P_SERVER || !sp->peer) {
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    connect_answer(sp->peer, STATUS_SUCCESS);
    done(c, STATUS_SUCCESS);
}

/* ---- sending: a request (its reply waited for) or a datagram ---- */

static uint32_t internal_reply(uint8_t *m, uint32_t len);

static void send_msg(struct call *c, int wait)
{
    struct lport *p = port_of(c, arg(c, 0));
    if (!p) {
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    uint8_t m[MAXMSG];
    uint32_t len = msg_read(c, arg(c, 1), m);
    if (!len) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (p->kind != P_CLIENT || !p->peer) {
        done(c, p->kind == P_CLIENT ? STATUS_PORT_DISCONNECTED : STATUS_INVALID_PORT_HANDLE);
        return;
    }
    uint32_t id = next_id++;
    msg_stamp(c, m, wait ? LPC_REQUEST : LPC_DATAGRAM, id);
    if (p->conn->internal) {
        uint32_t rl = internal_reply(m, len);
        if (wait) {
            msg_stamp(c, m, LPC_REPLY, id);
            done(c, msg_write(c, arg(c, 2), m, rl) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
        } else
            done(c, STATUS_SUCCESS);
        return;
    }
    if (wait) {
        struct lwait *w = calloc(1, sizeof *w);
        if (!w) {
            done(c, STATUS_NO_MEMORY);
            return;
        }
        w->kind = W_REPLY, w->c = c, w->p = p, w->id = id, w->buf = arg(c, 2);
        p->held++;
        w->next = lwaits;
        lwaits = w;
    }
    enqueue(p->conn, p, m, len);
    if (!wait)
        done(c, STATUS_SUCCESS);
}

void nt_request_port(struct call *c) { send_msg(c, 0); }
void nt_request_wait_reply_port_lpc(struct call *c) { send_msg(c, 1); }

/* a reply (the server's): to the client waiting with that MessageId; 0 or a status */
static uint32_t reply_to(struct call *c, uint64_t at)
{
    uint8_t m[MAXMSG];
    uint32_t len = msg_read(c, at, m);
    if (!len)
        return STATUS_ACCESS_VIOLATION;
    uint32_t id = *(uint32_t *)(m + 0x18);
    for (struct lwait *w = lwaits; w; w = w->next)
        if (w->kind == W_REPLY && w->id == id) {
            struct call *wc = w->c;
            *(uint16_t *)(m + 4) = LPC_REPLY;
            done(wc, msg_write(wc, w->buf, m, len) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
            wait_free(w);
            return 0;
        }
    return STATUS_REPLY_MESSAGE_MISMATCH;
}

/* ---- NtReplyPort(port, reply) ---- */

void nt_reply_port(struct call *c)
{
    if (!port_of(c, arg(c, 0))) {
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    done(c, reply_to(c, arg(c, 1)));
}

/* ---- NtReplyWaitReceivePort(port, context*, reply, message*), ...Ex(..., timeout*) ---- */

static void receive(struct call *c, struct lport *conn, uint64_t buf, uint64_t ctxp, uint64_t deadline, int listen)
{
    for (struct lmsg **mp = &conn->q; *mp; mp = &(*mp)->next) {
        struct lmsg *m = *mp;
        if (listen && *(uint16_t *)(m->data + 4) != LPC_CONNECTION_REQUEST)
            continue;
        *mp = m->next;
        if (!conn->q)
            conn->qend = &conn->q;
        else if (!m->next)
            conn->qend = mp;
        struct lwait tmp = { 0, W_RECV, c, conn, 0, buf, ctxp, 0, 0 };
        deliver(&tmp, m);
        msg_free(m);
        return;
    }
    struct lwait *w = calloc(1, sizeof *w);
    if (!w) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    w->kind = W_RECV, w->c = c, w->p = conn, w->buf = buf, w->ctxp = ctxp, w->deadline = deadline, w->listen = listen;
    conn->held++;
    w->next = lwaits;
    lwaits = w;
}

static void reply_wait_receive(struct call *c, int ex)
{
    struct lport *p = port_of(c, arg(c, 0));
    if (!p) {
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    if (arg(c, 2)) {
        uint32_t st = reply_to(c, arg(c, 2));
        if (st && st != STATUS_REPLY_MESSAGE_MISMATCH) {
            done(c, st);
            return;
        }
    }
    struct lport *conn = p->kind == P_CONN ? p : p->conn;
    if (!conn || p->kind == P_CLIENT) { /* (a client's receive: callbacks, none) */
        done(c, STATUS_INVALID_PORT_HANDLE);
        return;
    }
    uint64_t deadline = 0;
    if (ex && arg(c, 4)) {
        int64_t t;
        if (peek(c->q.pid, arg(c, 4), &t, 8)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if (t >= 0 && !conn->q) {       /* (absolute times: as "now"; 0: a poll) */
            done(c, STATUS_TIMEOUT_);
            return;
        }
        deadline = mono() + (uint64_t)(-t) * 100;
    }
    receive(c, conn, arg(c, 3), arg(c, 1), deadline, 0);
}

void nt_reply_wait_receive_port(struct call *c) { reply_wait_receive(c, 0); }
void nt_reply_wait_receive_port_ex(struct call *c) { reply_wait_receive(c, 1); }

/* receives that timed out */
void ports_tick(void)
{
    uint64_t now = 0;
    for (struct lwait *w = lwaits, *nx; w; w = nx) {
        nx = w->next;
        if ((w->kind != W_RECV && w->kind != W_IOCP) || !w->deadline)
            continue;
        if (!now)
            now = mono();
        if (now >= w->deadline) {
            done(w->c, STATUS_TIMEOUT_);
            wait_free(w);
        }
    }
}

/* ---- handles closed, calls gone ---- */

static void port_closed(struct lport *p)
{
    if (p->kind == P_CLIENT) {          /* (the server told: LPC_PORT_CLOSED from that client) */
        if (p->peer && p->conn && !p->conn->internal) {
            uint8_t m[HDR] = { 0 };
            *(uint16_t *)(m + 2) = HDR;
            *(uint16_t *)(m + 4) = LPC_PORT_CLOSED;
            *(uint64_t *)(m + 8) = NT_ID(p->pid);
            *(uint32_t *)(m + 0x18) = next_id++;
            enqueue(p->conn, p, m, HDR);
        }
        for (struct lwait *w = lwaits, *nx; w; w = nx) {
            nx = w->next;
            if (w->kind == W_REPLY && w->p == p) {
                done(w->c, STATUS_PORT_DISCONNECTED);
                wait_free(w);
            }
        }
    } else if (p->kind == P_SERVER && p->peer) {        /* (its client's requests: no reply will come) */
        struct lport *cp = p->peer;
        cp->peer = 0;
        p->peer = 0;
        if (cp->connecting) {           /* (never completed: refused; cp then gone) */
            connect_answer(cp, STATUS_PORT_CONNECTION_REFUSED);
            return;
        }
        cp->held++;                     /* (kept while its waits go) */
        for (struct lwait *w = lwaits, *nx; w; w = nx) {
            nx = w->next;
            if (w->kind == W_REPLY && w->p == cp) {
                done(w->c, STATUS_PORT_DISCONNECTED);
                wait_free(w);
            }
        }
        cp->held--;
        lp_put(cp);
    } else if (p->kind == P_CONN) {     /* (its name gone; who waits to connect: refused) */
        p->name[0] = 0;
        for (struct lport *q = ports; q; q = q->next)
            if (q->kind == P_CLIENT && q->conn == p && q->connecting)
                connect_answer(q, STATUS_PORT_CONNECTION_REFUSED);
        for (struct lwait *w = lwaits, *nx; w; w = nx) {
            nx = w->next;
            if (w->kind == W_REPLY && w->p->conn == p) {
                done(w->c, STATUS_PORT_DISCONNECTED);
                wait_free(w);
            }
        }
    }
}

void port_handle_close(struct handle *h)
{
    struct lport *p = (struct lport *)(uintptr_t)h->x[0];
    if (!p)
        return;
    h->x[0] = 0;
    p->held++;                          /* (kept through port_closed: its PORT_CLOSED message, delivered at once to
                                           a waiting server, lets go of it) */
    if (--p->handles == 0)
        port_closed(p);
    p->held--;
    lp_put(p);
}

void port_handle_dup(struct handle *h)
{
    struct lport *p = (struct lport *)(uintptr_t)h->x[0];
    if (p)
        p->handles++;
}

/* a thread's call gone (killed): its wait dropped */
int ports_gone(uint64_t tag)
{
    for (struct lwait *w = lwaits; w; w = w->next)
        if (w->c && w->c->q.tag == tag) {
            unask(w->c);
            thread_forget(w->c);
            free(w->c);
            wait_free(w);
            return 1;
        }
    for (struct lport *p = ports; p; p = p->next)
        if (p->connecting && p->connecting->q.tag == tag) {
            unask(p->connecting);
            thread_forget(p->connecting);
            free(p->connecting);
            p->connecting = 0;
            p->held--;
            lp_put(p);
            return 1;
        }
    return 0;
}

/* ---- I/O completion ports: NtCreateIoCompletion(handle*, access, oa, threads), NtOpenIoCompletion,
   NtSetIoCompletion(port, key, context, status, information): a packet queued; NtRemoveIoCompletion(port, key*,
   context*, iosb*, timeout*): the first packet, or the call waits for one (first come, first served);
   NtQueryIoCompletion: the packets queued. (Files bound to a port: not yet) ---- */

struct ipkt {
    struct ipkt *next;
    uint64_t key, ctx, status, info;
};
struct iocp {
    struct iocp *next;
    int refs;                           /* handles and waits */
    char name[256];
    struct ipkt *q, **qend;
    uint32_t n;
};
static struct iocp *iocps;

static void iocp_put(struct iocp *q)
{
    if (--q->refs > 0)
        return;
    while (q->q) {
        struct ipkt *k = q->q;
        q->q = k->next;
        free(k);
    }
    for (struct iocp **pp = &iocps; *pp; pp = &(*pp)->next)
        if (*pp == q) {
            *pp = q->next;
            break;
        }
    free(q);
}

static struct iocp *iocp_of(struct call *c, uint64_t h)
{
    struct handle *x = handle_get(c->q.pid, h, H_IOCP);
    return x ? (struct iocp *)(uintptr_t)x->x[0] : 0;
}

static void iocp_open(struct call *c, int create)
{
    char name[256] = "";
    uint32_t st = arg(c, 2) ? read_oa_name(c, arg(c, 2), name, sizeof name) : 0;
    if (st) {
        done(c, st);
        return;
    }
    struct iocp *q = 0;
    if (name[0])
        for (q = iocps; q && strcasecmp(q->name, name); q = q->next)
            ;
    if (!q && !create) {
        done(c, STATUS_OBJECT_NAME_NOT_FOUND);
        return;
    }
    if (q && create) {
        done(c, STATUS_OBJECT_NAME_COLLISION_);
        return;
    }
    if (!q) {
        q = calloc(1, sizeof *q);
        if (!q) {
            done(c, STATUS_NO_MEMORY);
            return;
        }
        snprintf(q->name, sizeof q->name, "%s", name);
        q->qend = &q->q;
        q->next = iocps;
        iocps = q;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_IOCP, &h);
    if (!hv) {
        if (!q->refs)
            q->refs = 1, iocp_put(q);
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->x[0] = (uint64_t)(uintptr_t)q;
    q->refs++;
    done(c, poke(c->q.pid, arg(c, 0), &hv, 8) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

void nt_create_io_completion(struct call *c) { iocp_open(c, 1); }
void nt_open_io_completion(struct call *c) { iocp_open(c, 0); }

void iocp_handle_close(struct handle *h)
{
    struct iocp *q = (struct iocp *)(uintptr_t)h->x[0];
    h->x[0] = 0;
    if (q)
        iocp_put(q);
}

void iocp_handle_dup(struct handle *h)
{
    struct iocp *q = (struct iocp *)(uintptr_t)h->x[0];
    if (q)
        q->refs++;
}

/* a packet to a waiter: its key, context, status; 0 if its memory is gone (the packet then queued) */
static int iocp_give(struct lwait *w, const struct ipkt *k)
{
    struct call *c = w->c;
    uint64_t sb[2] = { k->status, k->info };
    if ((w->buf && poke(c->q.pid, w->buf, &k->key, 8)) || (w->ctxp && poke(c->q.pid, w->ctxp, &k->ctx, 8)) ||
        (w->iosbp && poke(c->q.pid, w->iosbp, sb, 16))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return 0;
    }
    done(c, STATUS_SUCCESS);
    return 1;
}

void nt_set_io_completion(struct call *c)
{
    struct iocp *q = iocp_of(c, arg(c, 0));
    if (!q) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    done(c, iocp_post(q, arg(c, 1), arg(c, 2), (uint32_t)arg(c, 3), arg(c, 4 /* (5th: on the stack) */)) ? STATUS_NO_MEMORY
                                                                                              : STATUS_SUCCESS);
}

/* a packet to port q (a waiter's, or queued); -1: no memory */
int iocp_post(struct iocp *q, uint64_t key, uint64_t ctx, uint32_t status, uint64_t info)
{
    struct ipkt k = { 0, key, ctx, status, info };
    for (struct lwait *w = lwaits; w; w = w->next)
        if (w->kind == W_IOCP && w->q == q) {
            int ok = iocp_give(w, &k);
            wait_free(w);
            if (ok)
                return 0;
            break;
        }
    struct ipkt *p = malloc(sizeof *p);
    if (!p)
        return -1;
    *p = k;
    *q->qend = p;
    q->qend = &p->next;
    q->n++;
    return 0;
}

/* a port's object from pid's handle, referenced (0: not a port); iocp_unref lets it go */
struct iocp *iocp_ref(int pid, uint64_t h)
{
    struct handle *x = handle_get(pid, h, H_IOCP);
    struct iocp *q = x ? (struct iocp *)(uintptr_t)x->x[0] : 0;
    if (q)
        q->refs++;
    return q;
}

void iocp_unref(struct iocp *q)
{
    if (q)
        iocp_put(q);
}

void nt_remove_io_completion(struct call *c)
{
    struct iocp *q = iocp_of(c, arg(c, 0));
    if (!q) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    struct lwait tmp = { 0 };
    tmp.c = c, tmp.buf = arg(c, 1), tmp.ctxp = arg(c, 2), tmp.iosbp = arg(c, 3);
    if (q->q) {
        struct ipkt *k = q->q;
        q->q = k->next;
        if (!q->q)
            q->qend = &q->q;
        q->n--;
        iocp_give(&tmp, k);
        free(k);
        return;
    }
    uint64_t deadline = 0;
    if (arg(c, 4)) {
        int64_t t;
        if (peek(c->q.pid, arg(c, 4), &t, 8)) {
            done(c, STATUS_ACCESS_VIOLATION);
            return;
        }
        if (t >= 0) {                   /* (absolute times: as now; 0: a poll) */
            done(c, STATUS_TIMEOUT_);
            return;
        }
        deadline = mono() + (uint64_t)(-t) * 100;
    }
    struct lwait *w = calloc(1, sizeof *w);
    if (!w) {
        done(c, STATUS_NO_MEMORY);
        return;
    }
    *w = tmp;
    w->kind = W_IOCP, w->q = q, w->deadline = deadline;
    q->refs++;
    struct lwait **pp = &lwaits;        /* (at the end: first come, first served) */
    while (*pp)
        pp = &(*pp)->next;
    *pp = w;
}

/* NtQueryIoCompletion(port, IoCompletionBasicInformation 0, out, length, *length): Depth, the packets queued */
void nt_query_io_completion(struct call *c)
{
    struct iocp *q = iocp_of(c, arg(c, 0));
    if (!q) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    int32_t depth = (int32_t)q->n;
    if (arg(c, 1) != 0 || arg(c, 3) < 4) {
        done(c, arg(c, 1) ? STATUS_INVALID_PARAMETER : 0xC0000004u /* STATUS_INFO_LENGTH_MISMATCH */);
        return;
    }
    uint32_t len = 4;
    if (poke(c->q.pid, arg(c, 2), &depth, 4) || (arg(c, 4) && poke(c->q.pid, arg(c, 4), &len, 4))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* ---- NOT's own: the reference monitor's command port ---- */

static void internal_accept(struct lport *cp)
{
    struct lport *sp = lp_new(P_SERVER, 0);
    if (!sp) {
        connect_answer(cp, STATUS_NO_MEMORY);
        return;
    }
    sp->internal = 1;
    sp->conn = cp->conn;
    sp->peer = cp;
    cp->peer = sp;
    cp->accepted = 1;
    cp->info_len = 0;
    connect_answer(cp, STATUS_SUCCESS);
}

/* SEP_RM_API_MESSAGE: ApiNumber 0x28, ResultStatus 0x2C. Logon sessions made and deleted (NOT keeps none:
   success), audit settings taken */
static uint32_t internal_reply(uint8_t *m, uint32_t len)
{
    (void)len;
    if (verbose)
        fprintf(stderr, "not:   reference monitor: call %u\n", *(uint32_t *)(m + 0x28));
    *(uint32_t *)(m + 0x2C) = STATUS_SUCCESS;
    *(uint16_t *)m = 8;
    *(uint16_t *)(m + 2) = HDR + 8;
    return HDR + 8;
}

void ports_init(void)
{
    struct lport *rm = lp_new(P_CONN, 0);
    if (rm) {
        rm->internal = 1;
        snprintf(rm->name, sizeof rm->name, "\\SeRmCommandPort");
    }
    event_named_new("\\SeLsaInitEvent", 0, 1);
}
