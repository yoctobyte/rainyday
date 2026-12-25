/* NOT: Winsock's kernel half, AFD (the ancillary function driver), over Linux sockets.

   ws2_32 -> msafd (ReactOS's, unchanged) opens \Device\Afd\Endpoint with an EA "AfdOpenPacketXX" naming
   the transport (\Device\Tcp, \Device\Udp, \Device\RawIp\n) and drives it with NtDeviceIoControlFile:
   bind, connect, listen, accept, send and receive, select, event select. Each endpoint here is a Linux
   socket of NOT's own, non-blocking; an operation that cannot finish is kept, and finished as its socket
   becomes ready (the main loop polls them: afd_pollfds, afd_polled). As NT's I/O manager: an operation that
   pends answers STATUS_PENDING; its end writes the IOSB, sets the event, queues the APC or the completion
   port's packet (msafd's WSAAsyncSelect thread waits on one).

   The poll state (AFD_EVENT_*) is the driver's: msafd's select, WSAEventSelect and WSAAsyncSelect read it.
   Layouts: sdk/include/reactos/drivers/afd/shared.h (x64). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "not.h"

#define ST_TIMEOUT 0x00000102u
#define ST_CANT_WAIT 0xC00000D8u
#define ST_CANCELLED 0xC0000120u
#define ST_FILE_CLOSED 0xC0000128u      /* (msafd: WSAECONNRESET) */
#define ST_INVALID_CONNECTION 0xC0000140u
#define ST_INVALID_ADDRESS 0xC0000141u
#define ST_REMOTE_NOT_LISTENING 0xC00000BCu     /* (WSAECONNREFUSED) */
#define ST_NETWORK_UNREACHABLE 0xC000023Cu
#define ST_HOST_UNREACHABLE 0xC000023Du
#define ST_ADDRESS_ALREADY_EXISTS 0xC000020Au
#define ST_LOCAL_DISCONNECT 0xC000013Bu         /* (WSAECONNABORTED) */
#define ST_PROTOCOL_NOT_SUPPORTED 0xC000A013u
#define ST_INVALID_DEVICE_REQUEST 0xC0000010u
#define ST_IO_TIMEOUT 0xC00000B5u

/* the operations (_AFD_CONTROL_CODE(n, method): FILE_DEVICE_NETWORK << 12 | n << 2 | method) */
enum {
    BIND = 0, CONNECT = 1, START_LISTEN = 2, WAIT_FOR_LISTEN = 3, ACCEPT = 4, RECV = 5, RECV_DATAGRAM = 6,
    SEND = 7, SEND_DATAGRAM = 8, SELECT = 9, DISCONNECT = 10, GET_SOCK_NAME = 11, GET_PEER_NAME = 12,
    GET_TDI_HANDLES = 13, SET_INFO = 14, GET_CONTEXT_SIZE = 15, GET_CONTEXT = 16, SET_CONTEXT = 17,
    SET_CONNECT_DATA = 18, SET_CONNECT_OPTIONS = 19, SET_DISCONNECT_DATA = 20, SET_DISCONNECT_OPTIONS = 21,
    GET_CONNECT_DATA = 22, GET_CONNECT_OPTIONS = 23, GET_DISCONNECT_DATA = 24, GET_DISCONNECT_OPTIONS = 25,
    SET_CONNECT_DATA_SIZE = 26, SET_CONNECT_OPTIONS_SIZE = 27, SET_DISCONNECT_DATA_SIZE = 28,
    SET_DISCONNECT_OPTIONS_SIZE = 29, GET_INFO = 30, EVENT_SELECT = 33, ENUM_NETWORK_EVENTS = 34,
    DEFER_ACCEPT = 35, GET_PENDING_CONNECT_DATA = 41, SUPER_ACCEPT = 32, SUPER_CONNECT = 49,
};
/* the poll state's events, and their index in the status array (FD_*_BIT) */
enum {
    EV_RECEIVE = 1, EV_OOB = 2, EV_SEND = 4, EV_DISCONNECT = 8, EV_ABORT = 0x10, EV_CLOSE = 0x20,
    EV_CONNECT = 0x40, EV_ACCEPT = 0x80, EV_CONNECT_FAIL = 0x100,
};
enum { B_READ, B_WRITE, B_OOB, B_ACCEPT, B_CONNECT, B_CLOSE };
#define AF_IMMEDIATE 4
#define AF_OVERLAPPED 2
#define TDI_PEEK 0x80
#define TDI_RECV_EXPEDITED 0x40
#define TDI_SEND_EXPEDITED 0x20
#define WIN_AF_INET6 23

struct acc {                            /* a connection a listener took, till ACCEPT gives it a socket */
    struct acc *next;
    int fd, told;
    uint32_t seq;
};

struct afd {
    struct afd *next;
    int refs;                           /* handles */
    int fd;                             /* the Linux socket (-1: msafd's helper endpoint, or none) */
    int family, type, proto;
    int listening, connecting, connected, nonblock, oobinline, shut;
    int tdi;                            /* (\Device\Tcp and its kin, opened as TDI's: queries only) */
    uint32_t state, st[10];             /* PollState, PollStatus */
    uint32_t es_trig, es_dis;           /* event select: its events; those off till re-enabled */
    struct obj *es_ev;
    struct iocp *port;                  /* (FileCompletionInformation) */
    uint64_t key;
    uint32_t skip;                      /* (FileCompletionNotificationInformation: 1, no packet for a success at once) */
    void *ctx;                          /* SET_CONTEXT's (msafd's shared data) */
    uint32_t ctxlen;
    struct acc *accq;
    uint32_t seq;
};
static struct afd *afds;

enum { O_CONNECT, O_RECV, O_SEND, O_SELECT, O_LISTEN, O_ICMP, O_SUPER_ACCEPT };
struct aop {
    struct aop *next;
    int kind;
    struct afd *a;                      /* (O_SELECT: 0; its handles are looked up as it is tried) */
    int pid, tid;
    uint64_t iosb, apc, apcctx, key;
    struct obj *event;
    struct iocp *port;
    uint64_t in, out;
    uint32_t inlen, outlen;
    uint32_t afdflags, tdiflags;
    uint64_t addr, addrlen;             /* (datagram receives: where the sender goes) */
    uint8_t *data;                      /* (sends: what is left; selects: the handles) */
    size_t len, sent;
    uint64_t deadline;                  /* (selects: CLOCK_MONOTONIC ns; 0: none) */
    int exclusive, count;
    int wow, kept;                      /* (a 32-bit program's, 0200: its structures i386's; kept: past its call) */
    uint64_t iosb32;                    /* (and its own IO_STATUS_BLOCK32, written when done: wow64's 64-bit one
                                           was its call's, gone) */
};
static struct aop *ops;

static uint64_t mono(void)
{
    return not_mono();
}

static uint32_t from_errno_net(int e)
{
    switch (e) {
    case EAGAIN: return ST_CANT_WAIT;
    case ECONNRESET: case EPIPE: return ST_FILE_CLOSED;
    case ECONNREFUSED: return ST_REMOTE_NOT_LISTENING;
    case ECONNABORTED: return ST_LOCAL_DISCONNECT;
    case ETIMEDOUT: return ST_IO_TIMEOUT;
    case ENETUNREACH: case ENETDOWN: return ST_NETWORK_UNREACHABLE;
    case EHOSTUNREACH: case EHOSTDOWN: return ST_HOST_UNREACHABLE;
    case EADDRINUSE: return ST_ADDRESS_ALREADY_EXISTS;
    case EADDRNOTAVAIL: return ST_INVALID_ADDRESS;
    case EACCES: case EPERM: return STATUS_ACCESS_DENIED;
    case ENOTCONN: return ST_INVALID_CONNECTION;
    case EMSGSIZE: return STATUS_BUFFER_OVERFLOW;
    case ENOBUFS: case ENOMEM: return STATUS_INSUFFICIENT_RESOURCES;
    case EAFNOSUPPORT: case EPROTONOSUPPORT: case ESOCKTNOSUPPORT: return ST_PROTOCOL_NOT_SUPPORTED;
    case EFAULT: return STATUS_ACCESS_VIOLATION;
    case EINVAL: case EISCONN: case EALREADY: return STATUS_INVALID_PARAMETER;
    default: return STATUS_UNSUCCESSFUL;
    }
}

static int nt_error(uint32_t st) { return (st >> 30) == 3; }

static void write_iosb(int pid, uint64_t at, uint32_t st, uint64_t info)
{
    uint64_t io[2] = { st, info };
    if (at)
        poke(pid, at, io, sizeof io);
}

/* ---- addresses: TRANSPORT_ADDRESS {LONG count; {USHORT length; USHORT type; UCHAR address[length]}}
   (type and address: a sockaddr's family and sa_data; AF_INET6 is 23 on Windows) ---- */

static int ta_to_sa(const uint8_t *ta, size_t n, struct sockaddr_storage *sa, socklen_t *salen)
{
    if (n < 8)
        return -1;
    uint16_t len, type;
    memcpy(&len, ta + 4, 2), memcpy(&type, ta + 6, 2);
    if (len > n - 8 || len + 2u > sizeof *sa)
        return -1;
    memset(sa, 0, sizeof *sa);
    sa->ss_family = type == WIN_AF_INET6 ? AF_INET6 : type;
    memcpy((uint8_t *)sa + 2, ta + 8, len);
    *salen = sa->ss_family == AF_INET ? sizeof(struct sockaddr_in)
           : sa->ss_family == AF_INET6 ? sizeof(struct sockaddr_in6) : (socklen_t)(len + 2);
    return 0;
}

static size_t sa_to_ta(const struct sockaddr_storage *sa, socklen_t salen, uint8_t *ta)
{
    uint32_t count = 1;
    uint16_t len = (uint16_t)(salen - 2), type = sa->ss_family == AF_INET6 ? WIN_AF_INET6 : sa->ss_family;
    memcpy(ta, &count, 4), memcpy(ta + 4, &len, 2), memcpy(ta + 6, &type, 2);
    memcpy(ta + 8, (const uint8_t *)sa + 2, len);
    return 8 + (size_t)len;
}

/* a plain sockaddr, Windows' (datagram receives) */
static size_t sa_to_win(const struct sockaddr_storage *sa, socklen_t salen, uint8_t *out)
{
    memcpy(out, sa, salen);
    uint16_t type = sa->ss_family == AF_INET6 ? WIN_AF_INET6 : sa->ss_family;
    memcpy(out, &type, 2);
    return salen;
}

/* ---- endpoints ---- */

static struct afd *afd_of(struct handle *h) { return (struct afd *)(uintptr_t)h->x[0]; }

static void op_finish(struct aop *o, uint32_t st, uint64_t info);

static void afd_free(struct afd *a)
{
    for (struct aop *o = ops, *n; o; o = n) {       /* (its operations: cancelled, as NT's cleanup) */
        n = o->next;
        if (o->a == a)
            op_finish(o, ST_CANCELLED, 0);
    }
    for (struct afd **pp = &afds; *pp; pp = &(*pp)->next)
        if (*pp == a) {
            *pp = a->next;
            break;
        }
    while (a->accq) {
        struct acc *x = a->accq;
        a->accq = x->next;
        close(x->fd);
        free(x);
    }
    if (a->fd >= 0)
        close(a->fd);
    if (a->es_ev)
        obj_put(a->es_ev);
    iocp_unref(a->port);
    free(a->ctx);
    free(a);
}

void afd_handle_dup(struct handle *h)
{
    if (afd_of(h))
        afd_of(h)->refs++;
}

void afd_handle_close(struct handle *h)
{
    struct afd *a = afd_of(h);
    h->x[0] = 0;
    if (a && --a->refs <= 0)
        afd_free(a);
}

void afds_process_gone(int pid)
{
    for (struct aop *o = ops, *n; o; o = n) {
        n = o->next;
        if (o->pid == pid)
            op_finish(o, ST_CANCELLED, 0);
    }
}

/* the transport's name: the socket's family, type and protocol */
static int transport(const char *name, int *family, int *type, int *proto)
{
    *family = AF_INET, *proto = 0;
    if (!strncasecmp(name, "\\Device\\Tcp", 11))
        *type = SOCK_STREAM, *family = name[11] == '6' ? AF_INET6 : AF_INET;
    else if (!strncasecmp(name, "\\Device\\Udp", 11))
        *type = SOCK_DGRAM, *family = name[11] == '6' ? AF_INET6 : AF_INET;
    else if (!strncasecmp(name, "\\Device\\RawIp", 13)) {
        *type = SOCK_RAW, *family = name[13] == '6' ? AF_INET6 : AF_INET;
        const char *n = strrchr(name, '\\');
        *proto = n && n[1] >= '0' && n[1] <= '9' ? atoi(n + 1) : 0;
    } else
        return -1;
    return 0;
}

/* NtCreateFile(\Device\Afd\..., EA "AfdOpenPacketXX" = {EndpointFlags, GroupID, SizeOfTransportName,
   TransportName}); no EA (msafd's \Device\Afd\AsyncSelectHlp): an endpoint without a socket */
int afd_open(struct call *c, const char *nt, uint64_t ea, uint32_t ealen)
{
    int family = 0, type = 0, proto = 0, fd = -1, tdi = 0;
    if (!transport(nt, &family, &type, &proto) || !strcasecmp(nt, "\\Device\\Ip"))
        tdi = 1, ea = 0;                /* (TDI's devices: wshtcpip and iphlpapi ask them about the stack) */
    else if (strncasecmp(nt, "\\Device\\Afd", 11) || (nt[11] && nt[11] != '\\'))
        return 0;
    family = type = proto = 0;
    if (ea && ealen >= 8 + 16 + 12) {
        uint8_t *b = malloc(ealen);
        if (!b || peek(c->q.pid, ea, b, ealen)) {
            free(b);
            done(c, b ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY);
            return 1;
        }
        uint8_t nlen = b[5];
        uint16_t vlen;
        memcpy(&vlen, b + 6, 2);
        size_t v = 8 + (size_t)nlen + 1;
        uint32_t tlen = 0;
        if (v + 12 <= ealen && v + vlen <= ealen)
            memcpy(&tlen, b + v + 8, 4);
        char name[128];
        size_t k = 0;
        for (size_t i = 0; i < tlen / 2 && k + 1 < sizeof name && v + 12 + 2 * i + 1 < ealen; i++)
            name[k++] = (char)b[v + 12 + 2 * i];
        name[k] = 0;
        free(b);
        if (!tlen || transport(name, &family, &type, &proto)) {
            fprintf(stderr, "not: AFD: transport \"%s\": not known\n", name);
            done(c, ST_PROTOCOL_NOT_SUPPORTED);
            return 1;
        }
        fd = socket(family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, proto);
        if (fd < 0 && type == SOCK_RAW && (proto == IPPROTO_ICMP || proto == IPPROTO_ICMPV6))
            fd = socket(family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, proto);  /* (a ping socket) */
        if (fd < 0) {
            uint32_t st = from_errno_net(errno);
            done(c, st == STATUS_UNSUCCESSFUL ? STATUS_INSUFFICIENT_RESOURCES : st);
            return 1;
        }
        if (verbose)
            fprintf(stderr, "not:   AFD endpoint %s: socket %d\n", name, fd);
    }
    struct afd *a = calloc(1, sizeof *a);
    struct handle *h;
    uint64_t hv = a ? handle_new(c->q.pid, H_AFD, &h) : 0;
    if (!hv) {
        free(a);
        if (fd >= 0)
            close(fd);
        done(c, a ? STATUS_INSUFFICIENT_RESOURCES : STATUS_NO_MEMORY);
        return 1;
    }
    a->fd = fd, a->family = family, a->type = type, a->proto = proto, a->refs = 1, a->tdi = tdi;
    a->next = afds, afds = a;
    h->x[0] = (uint64_t)(uintptr_t)a;
    h->name = strdup(nt);
    h->access = (uint32_t)arg(c, 1);
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return 1;
    }
    write_iosb(c->q.pid, arg(c, 3), STATUS_SUCCESS, 1 /* FILE_OPENED */);
    done(c, STATUS_SUCCESS);
    return 1;
}

/* NtSetInformationFile: FileCompletionInformation (30) {port, key} */
int afd_set_info(struct call *c, struct handle *h)
{
    struct afd *a = afd_of(h);
    uint32_t cls = (uint32_t)arg(c, 4), len = (uint32_t)arg(c, 3);
    if (cls == 41 && a) {               /* FileCompletionNotificationInformation (SetFileCompletionNotificationModes) */
        uint32_t f;
        if (len < 4 || peek(c->q.pid, arg(c, 2), &f, 4)) {
            done(c, len < 4 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
            return 1;
        }
        a->skip = f;                    /* (2, the handle's own event not set: NOT never sets it) */
        write_iosb(c->q.pid, arg(c, 1), STATUS_SUCCESS, 0);
        done(c, STATUS_SUCCESS);
        return 1;
    }
    if (cls != 30 || !a)
        return 0;
    uint64_t b[2];
    if (len < 16 || peek(c->q.pid, arg(c, 2), b, 16)) {
        done(c, len < 16 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION);
        return 1;
    }
    struct iocp *q = iocp_ref(c->q.pid, b[0]);
    if (!q) {
        done(c, STATUS_INVALID_HANDLE);
        return 1;
    }
    iocp_unref(a->port);
    a->port = q, a->key = b[1];
    write_iosb(c->q.pid, arg(c, 1), STATUS_SUCCESS, 0);
    done(c, STATUS_SUCCESS);
    return 1;
}

/* ---- the poll state ---- */

static void select_try_all(void);
static uint64_t connect_data_sent(struct aop *o);
static struct afd *afd_at(int pid, uint64_t h);

static void es_signal(struct afd *a)
{
    if (a->es_ev && (a->state & a->es_trig & ~a->es_dis))
        event_obj_set(a->es_ev, 1);
}

static void set_ev(struct afd *a, uint32_t ev, int bit, uint32_t st)
{
    a->state |= ev;
    if (bit >= 0)
        a->st[bit] = st;
}

/* the socket as it is now (a poll that does not wait): the state's events */
static void refresh(struct afd *a)
{
    if (a->fd < 0)
        return;
    struct pollfd p = { a->fd, POLLIN | POLLOUT | POLLPRI | POLLRDHUP, 0 };
    if (poll(&p, 1, 0) < 0)
        return;
    short r = p.revents;
    if (a->listening) {
        int ready = (r & POLLIN) != 0;
        for (struct acc *x = a->accq; x; x = x->next)
            ready |= !x->told;
        if (ready)
            set_ev(a, EV_ACCEPT, B_ACCEPT, 0);
        else
            a->state &= ~EV_ACCEPT;
    } else if (a->connecting) {
        if (r & (POLLOUT | POLLERR | POLLHUP)) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(a->fd, SOL_SOCKET, SO_ERROR, &e, &el);
            a->connecting = 0;
            uint32_t st = e ? from_errno_net(e) : STATUS_SUCCESS;
            if (e)
                set_ev(a, EV_CONNECT_FAIL, B_CONNECT, st);
            else
                a->connected = 1, set_ev(a, EV_CONNECT, B_CONNECT, 0);
            for (struct aop *o = ops, *n; o; o = n) {
                n = o->next;
                if (o->a == a && o->kind == O_CONNECT)
                    op_finish(o, st, !e ? connect_data_sent(o) : 0);
            }
            if (!e)
                refresh(a);
        }
    } else if (a->connected || a->type != SOCK_STREAM) {
        int avail = 0;
        if (r & POLLIN)
            ioctl(a->fd, FIONREAD, &avail);
        if (avail > 0 || ((r & POLLIN) && a->type != SOCK_STREAM))
            set_ev(a, EV_RECEIVE, B_READ, 0);
        else
            a->state &= ~EV_RECEIVE;
        if (a->type == SOCK_STREAM && !avail && (r & (POLLIN | POLLRDHUP | POLLHUP | POLLERR))) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(a->fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (e || (r & POLLERR))
                set_ev(a, EV_ABORT | EV_CLOSE, B_CLOSE, e ? from_errno_net(e) : ST_FILE_CLOSED);
            else
                set_ev(a, EV_DISCONNECT, B_CLOSE, 0);
        }
        if ((r & POLLOUT) && !(a->shut & 2))
            set_ev(a, EV_SEND, B_WRITE, 0);
        else
            a->state &= ~EV_SEND;
        if (r & POLLPRI)
            set_ev(a, EV_OOB, B_OOB, 0);
        else
            a->state &= ~EV_OOB;
    }
    es_signal(a);
}

/* SUPER_CONNECT's (ConnectEx's) data, sent once connected: how much went (a stream's send buffer takes a first
   send whole in practice; what did not go is not retried: ConnectEx reports what was sent) */
static uint64_t connect_data_sent(struct aop *o)
{
    if (!o->data || !o->len || o->a->fd < 0)
        return 0;
    ssize_t n = send(o->a->fd, o->data, o->len, MSG_NOSIGNAL | MSG_DONTWAIT);
    return n > 0 ? (uint64_t)n : 0;
}

/* ---- operations: answered now, or kept till their socket is ready ---- */

/* the call as an operation (its IOSB, event, APC or port) */
static struct aop *op_new(struct call *c, struct afd *a, int kind)
{
    struct aop *o = calloc(1, sizeof *o);
    if (!o)
        return 0;
    o->kind = kind, o->a = a, o->pid = c->q.pid, o->tid = c->q.tid;
    o->iosb = arg(c, 4), o->apc = arg(c, 2), o->apcctx = arg(c, 3);
    if ((o->wow = wow_process(c))) {    /* (Wine's wow64: the 64-bit block's Pointer is the program's own 32-bit one) */
        uint64_t p32 = 0;
        if (o->iosb && !peek(c->q.pid, o->iosb, &p32, 8) && p32 && p32 < 0x100000000ull)
            o->iosb32 = p32;
    }
    o->in = arg(c, 6), o->inlen = (uint32_t)arg(c, 7), o->out = arg(c, 8), o->outlen = (uint32_t)arg(c, 9);
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_AFD);
    struct afd *self = h ? afd_of(h) : 0;
    if (self && self->port)             /* (the port: the endpoint's, which outlives its operations) */
        o->port = self->port, o->key = self->key;
    if (kind == O_SELECT)
        o->a = self;
    if (arg(c, 1)) {
        o->event = event_ref(c->q.pid, arg(c, 1));
        if (o->event)                   /* (cleared as the operation starts, as NT's I/O manager does) */
            event_obj_set(o->event, 0);
    }
    return o;
}

static void op_free(struct aop *o)
{
    if (o->event)
        obj_put(o->event);
    free(o->data);
    free(o);
}

static void op_unlink(struct aop *o)
{
    for (struct aop **pp = &ops; *pp; pp = &(*pp)->next)
        if (*pp == o) {
            *pp = o->next;
            return;
        }
}

/* the end of an operation: the IOSB, the event, the APC or the port's packet (failures: the status only) */
static void op_signal(struct aop *o, uint32_t st, uint64_t info)
{
    if (!process_alive(o->pid))
        return;
    if (o->iosb32) {                    /* (a 32-bit program's own block; before its call is answered wow64's too: a
                                           call that then says STATUS_PENDING is not copied back by wow64) */
        uint32_t io32[2] = { st, (uint32_t)info };
        poke(o->pid, o->iosb32, io32, sizeof io32);
    }
    if (!o->kept || !o->iosb32)
        write_iosb(o->pid, o->iosb, st, info);
    if (o->event)
        event_obj_set(o->event, 1);
    if (o->port)
        iocp_post(o->port, o->key, o->apcctx, st, info);
    else if (o->apc)
        apc_queue(o->pid, o->tid, o->apc, o->apcctx, o->iosb32 ? o->iosb32 : o->iosb, 0);
}

static void op_finish(struct aop *o, uint32_t st, uint64_t info)
{
    if (verbose)
        fprintf(stderr, "not:   AFD operation %d of %d/%d done: %#x, %llu\n", o->kind, o->pid, o->tid, st,
                (unsigned long long)info);
    op_unlink(o);
    op_signal(o, st, info);
    op_free(o);
}

/* answered now: errors as NT's (the status, nothing signalled), else as an operation's end */
static void answer(struct call *c, struct aop *o, uint32_t st, uint64_t info)
{
    if (verbose)
        fprintf(stderr, "not:   AFD answer %#x, %llu\n", st, (unsigned long long)info);
    if (nt_error(st)) {
        write_iosb(c->q.pid, arg(c, 4), st, info);
        if (o)
            op_free(o);
        done(c, st);
        return;
    }
    if (o) {
        if (st == STATUS_SUCCESS && o->a && (o->a->skip & 1))
            o->port = 0;                /* (FILE_SKIP_COMPLETION_PORT_ON_SUCCESS: the caller has it from the call) */
        op_signal(o, st, info);
        op_free(o);
    } else
        write_iosb(c->q.pid, arg(c, 4), st, info);
    done(c, st);
}

static void keep(struct call *c, struct aop *o)
{
    o->next = 0, o->kept = 1;
    struct aop **pp = &ops;
    while (*pp)
        pp = &(*pp)->next;
    *pp = o;
    if (!o->iosb32)                     /* (a 32-bit program's: its 64-bit block left as wow64 made it, its Pointer the program's own: written, wow64 copied that
           PENDING over the 32-bit block an end NOT had already written: a recv that failed, at random) */
        write_iosb(c->q.pid, o->iosb, STATUS_PENDING, 0);
    done(c, STATUS_PENDING);
}

/* ---- a 32-bit program's structures (0200): i386's in b widened in place to x64's, the new length ---- */

static uint32_t afd_in64(int op, uint8_t *b, uint32_t n)
{
    uint32_t w[16] = { 0 };
    uint64_t q;
    memcpy(w, b, n < sizeof w ? n : sizeof w);
    switch (op) {
    case RECV: case SEND:               /* AFD_RECV_INFO, AFD_SEND_INFO {BufferArray; BufferCount, AfdFlags, TdiFlags} */
    case RECV_DATAGRAM: case SEND_DATAGRAM:
        if (n < 16)
            return n;
        if (op == SEND_DATAGRAM && n < 56)
            return n;
        memset(b, 0, op == SEND_DATAGRAM ? 104 : op == RECV_DATAGRAM ? 40 : 24);
        q = w[0], memcpy(b, &q, 8);
        memcpy(b + 8, &w[1], 12);
        if (op == RECV_DATAGRAM && n >= 24) {   /* (Address, AddressLength) */
            q = w[4], memcpy(b + 24, &q, 8);
            q = w[5], memcpy(b + 32, &q, 8);
            return 40;
        }
        if (op == SEND_DATAGRAM) {      /* (TdiConnection's RemoteAddressLength, RemoteAddress: at 48, 52) */
            memcpy(b + 88, &w[12], 4);
            q = w[13], memcpy(b + 96, &q, 8);
            return 104;
        }
        return op == RECV_DATAGRAM ? 24 : 24;
    case ACCEPT:                        /* AFD_ACCEPT_DATA {UseSAN, SequenceNumber; HANDLE} */
        if (n < 12)
            return n;
        q = w[2], memcpy(b + 8, &q, 8);
        return 16;
    case EVENT_SELECT:                  /* AFD_EVENT_SELECT_INFO {HANDLE EventObject; ULONG Events} */
        if (n < 8)
            return n;
        q = w[0], memcpy(b, &q, 8);
        memcpy(b + 8, &w[1], 4);
        return 16;
    case ENUM_NETWORK_EVENTS:           /* AFD_ENUM_NETWORK_EVENTS_INFO {HANDLE Event; PollEvents; EventStatus[10]} */
        if (n < 48)
            return n;
        memmove(b + 8, b + 4, 44);
        q = w[0], memcpy(b, &q, 8);
        return 52;
    }
    return n;
}

/* ---- receive and send ---- */

/* the operation's buffers (AFD_WSABUF {UINT len; PCHAR buf}): how many, and their total */
static int wsabufs(int pid, uint64_t at, uint32_t n, uint64_t (*b)[2], size_t *total, int wow)
{
    *total = 0;
    if (n > 64)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t e[2];
        uint32_t e32[2];                /* (a 32-bit program's: {UINT len; PCHAR buf}, 8 bytes) */
        if (wow ? peek(pid, at + 8 * i, e32, 8) : peek(pid, at + 16 * i, e, 16))
            return -1;
        if (wow)
            e[0] = e32[0], e[1] = e32[1];
        b[i][0] = (uint32_t)e[0], b[i][1] = e[1];
        *total += b[i][0];
    }
    return 0;
}

/* a receive tried: 0 done (o answered), 1 nothing yet */
static int try_recv(struct aop *o, uint32_t *st, uint64_t *info)
{
    struct afd *a = o->a;
    uint64_t (*b)[2] = (uint64_t (*)[2])o->data;
    uint32_t n = (uint32_t)o->count;
    size_t total = o->len;
    if (total > (1u << 20))
        total = 1u << 20;
    uint8_t *buf = malloc(total ? total : 1);
    if (!buf) {
        *st = STATUS_NO_MEMORY, *info = 0;
        return 0;
    }
    struct sockaddr_storage sa;
    socklen_t salen = sizeof sa;
    int fl = MSG_DONTWAIT | (o->tdiflags & TDI_PEEK ? MSG_PEEK : 0) |
             (o->tdiflags & TDI_RECV_EXPEDITED ? MSG_OOB : 0) | (a->type != SOCK_STREAM ? MSG_TRUNC : 0);
    ssize_t r = a->fd < 0 ? (errno = ENOTCONN, -1) : recvfrom(a->fd, buf, total, fl, (struct sockaddr *)&sa, &salen);
    if (r < 0 && errno == EAGAIN) {
        free(buf);
        if ((o->afdflags & AF_IMMEDIATE) && !(o->afdflags & AF_OVERLAPPED)) {
            *st = ST_CANT_WAIT, *info = 0;
            return 0;
        }
        return 1;
    }
    if (r < 0) {
        free(buf);
        *st = from_errno_net(errno), *info = 0;
        return 0;
    }
    size_t got = (size_t)r < total ? (size_t)r : total, k = 0;
    for (uint32_t i = 0; i < n && k < got; i++) {
        size_t m = b[i][0] < got - k ? b[i][0] : got - k;
        if (poke(o->pid, b[i][1], buf + k, m)) {
            free(buf);
            *st = STATUS_ACCESS_VIOLATION, *info = 0;
            return 0;
        }
        k += m;
    }
    free(buf);
    if (o->addr) {                      /* (a datagram's sender: a sockaddr, its length at the int*) */
        int32_t room = 0;
        uint8_t w[sizeof sa];
        if (o->addrlen && !peek(o->pid, o->addrlen, &room, 4) && room > 0) {
            size_t m = sa_to_win(&sa, salen, w);
            if (m > (size_t)room)
                m = (size_t)room;
            int32_t ml = (int32_t)m;
            poke(o->pid, o->addr, w, m);
            poke(o->pid, o->addrlen, &ml, 4);
        }
    }
    *st = (size_t)r > total ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, *info = got;
    a->es_dis &= ~(o->tdiflags & TDI_RECV_EXPEDITED ? EV_OOB : EV_RECEIVE);
    return 0;
}

/* a send tried: 0 done, 1 more to send */
static int try_send(struct aop *o, uint32_t *st, uint64_t *info)
{
    struct afd *a = o->a;
    while (o->sent < o->len) {
        ssize_t r = a->fd < 0 ? (errno = ENOTCONN, -1)
                  : o->addr ? sendto(a->fd, o->data, o->len, MSG_DONTWAIT | MSG_NOSIGNAL,
                                     (struct sockaddr *)(o->data + o->len), (socklen_t)o->addrlen)
                  : send(a->fd, o->data + o->sent, o->len - o->sent,
                         MSG_DONTWAIT | MSG_NOSIGNAL | (o->tdiflags & TDI_SEND_EXPEDITED ? MSG_OOB : 0));
        if (r < 0 && errno == EAGAIN) {
            a->state &= ~EV_SEND;
            if ((o->afdflags & AF_IMMEDIATE) && !(o->afdflags & AF_OVERLAPPED)) {
                *st = o->sent ? STATUS_SUCCESS : ST_CANT_WAIT, *info = o->sent;
                return 0;
            }
            return 1;
        }
        if (r < 0) {
            *st = from_errno_net(errno), *info = o->sent;
            return 0;
        }
        o->sent += o->addr ? o->len : (size_t)r;
    }
    *st = STATUS_SUCCESS, *info = o->sent;
    a->es_dis &= ~EV_SEND;
    return 0;
}

/* a listener's next connection: the first not yet told, or one taken now; 0: none */
static struct acc *acc_next(struct afd *a)
{
    for (struct acc *x = a->accq; x; x = x->next)
        if (!x->told)
            return x;
    struct sockaddr_storage sa;
    socklen_t salen = sizeof sa;
    int fd = accept4(a->fd, (struct sockaddr *)&sa, &salen, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0)
        return 0;
    struct acc *x = calloc(1, sizeof *x), **pp = &a->accq;
    if (!x) {
        close(fd);
        return 0;
    }
    x->fd = fd, x->seq = ++a->seq;
    while (*pp)
        pp = &(*pp)->next;
    *pp = x;
    return x;
}

/* WAIT_FOR_LISTEN: AFD_RECEIVED_ACCEPT_DATA {ULONG SequenceNumber; TRANSPORT_ADDRESS} into out */
static int try_listen(struct aop *o, uint32_t *st, uint64_t *info)
{
    struct acc *x = acc_next(o->a);
    if (!x)
        return 1;
    struct sockaddr_storage sa;
    socklen_t salen = sizeof sa;
    uint8_t b[4 + 8 + sizeof sa];
    memset(&sa, 0, sizeof sa);
    getpeername(x->fd, (struct sockaddr *)&sa, &salen);
    memcpy(b, &x->seq, 4);
    size_t n = 4 + sa_to_ta(&sa, salen, b + 4);
    if (n > o->outlen)
        n = o->outlen;
    if (poke(o->pid, o->out, b, n)) {
        *st = STATUS_ACCESS_VIOLATION, *info = 0;
        return 0;
    }
    x->told = 1;
    o->a->es_dis &= ~EV_ACCEPT;
    *st = STATUS_SUCCESS, *info = n;
    return 0;
}

/* SUPER_ACCEPT (AcceptEx): the listener's next connection given to the accept socket (as WAIT_FOR_LISTEN and
   ACCEPT together), then into out: the receive data (what is there now, up to ReceiveDataLength: not waited
   for), the local address, the remote one, each a Windows sockaddr at its area's start and its length in the
   area's last WORD (where msafd's GetAcceptExSockaddrs reads it). o->addr: the accept socket's handle;
   afdflags, tdiflags, addrlen: the three lengths */
static int try_super_accept(struct aop *o, uint32_t *st, uint64_t *info)
{
    struct afd *t = afd_at(o->pid, o->addr);
    uint32_t r = o->afdflags, l = o->tdiflags, m = (uint32_t)o->addrlen;
    if (!t || t == o->a || (uint64_t)r + l + m > o->outlen || l < 18 || m < 18) {
        *st = STATUS_INVALID_PARAMETER, *info = 0;
        return 0;
    }
    struct acc *x = acc_next(o->a);
    if (!x)
        return 1;
    for (struct acc **pp = &o->a->accq; *pp; pp = &(*pp)->next)
        if (*pp == x) {
            *pp = x->next;
            break;
        }
    if (t->fd >= 0)
        close(t->fd);
    t->fd = x->fd, t->connected = 1, t->connecting = 0, t->listening = 0, t->state = 0;
    free(x);
    uint8_t *b = calloc(1, (size_t)r + l + m);
    if (!b) {
        *st = STATUS_NO_MEMORY, *info = 0;
        return 0;
    }
    ssize_t got = r ? recv(t->fd, b, r, MSG_DONTWAIT) : 0;
    if (got < 0)
        got = 0;
    for (int peer = 0; peer < 2; peer++) {
        struct sockaddr_storage sa;
        socklen_t salen = sizeof sa;
        uint32_t at = peer ? r + l : r, room = peer ? m : l;
        memset(&sa, 0, sizeof sa);
        if ((peer ? getpeername : getsockname)(t->fd, (struct sockaddr *)&sa, &salen) || salen > room - 2)
            continue;
        uint16_t n = (uint16_t)sa_to_win(&sa, salen, b + at);
        memcpy(b + at + room - 2, &n, 2);
    }
    int bad = poke(o->pid, o->out, b, (size_t)r + l + m);
    free(b);
    o->a->es_dis &= ~EV_ACCEPT;
    refresh(t);
    *st = bad ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS, *info = bad ? 0 : (uint64_t)got;
    return 0;
}

/* ---- select: AFD_POLL_INFO {LARGE_INTEGER Timeout; ULONG HandleCount; ULONG_PTR Exclusive;
   {SOCKET Handle; ULONG Events; NTSTATUS Status} Handles[]}; the answer in place: Events = those that are
   so, Status 0 ---- */

static struct afd *afd_at(int pid, uint64_t h)
{
    struct handle *x = handle_get(pid, h, H_AFD);
    return x ? afd_of(x) : 0;
}

/* a select's handles and what each got, back where the program has them (a 32-bit one's: i386's AFD_HANDLEs);
   the answer's size, 0 when they could not be written */
static uint32_t poll_out(struct aop *o)
{
    if (!o->wow)
        return poke(o->pid, o->out + 24, o->data, 16 * (size_t)o->count) ? 0 : 24 + 16 * (uint32_t)o->count;
    for (int i = 0; i < o->count; i++) {
        uint32_t e32[3];
        uint64_t h;
        memcpy(&h, o->data + 16 * i, 8), memcpy(&e32[1], o->data + 16 * i + 8, 8);
        e32[0] = (uint32_t)h;
        if (poke(o->pid, o->out + 16 + 12 * (uint64_t)i, e32, 12))
            return 0;
    }
    return 16 + 12 * (uint32_t)o->count;
}

/* 0: answered; 1: nothing yet */
static int try_select(struct aop *o, int timed_out, uint32_t *st, uint64_t *info)
{
    int hit = 0;
    for (int i = 0; i < o->count; i++) {
        uint8_t *e = o->data + 16 * i;
        uint64_t h;
        uint32_t want, got = 0;
        memcpy(&h, e, 8), memcpy(&want, e + 8, 4);
        struct afd *a = afd_at(o->pid, h);
        if (!a) {
            if (o->exclusive) {         /* (its socket closed: msafd's async select ends) */
                *st = ST_CANCELLED, *info = 0;
                return 0;
            }
            continue;
        }
        got = want & a->state;
        hit += got != 0;
    }
    if (!hit && !timed_out)
        return 1;
    for (int i = 0; i < o->count; i++) {
        uint8_t *e = o->data + 16 * i;
        uint64_t h;
        uint32_t want, zero = 0;
        memcpy(&h, e, 8), memcpy(&want, e + 8, 4);
        struct afd *a = afd_at(o->pid, h);
        uint32_t got = a ? want & a->state : 0;
        memcpy(e + 8, &got, 4), memcpy(e + 12, &zero, 4);
    }
    poke(o->pid, o->out + 8, &o->count, 4);
    uint32_t n = poll_out(o);
    if (!n) {
        *st = STATUS_ACCESS_VIOLATION, *info = 0;
        return 0;
    }
    *st = hit ? STATUS_SUCCESS : ST_TIMEOUT, *info = n;
    return 0;
}

static void select_try_all(void)
{
    for (struct aop *o = ops, *n; o; o = n) {
        n = o->next;
        uint32_t st;
        uint64_t info;
        if (o->kind == O_SELECT && !try_select(o, 0, &st, &info))
            op_finish(o, st, info);
    }
}

/* ---- ICMP echo (IcmpSendEcho: \Device\Ip's IOCTL_ICMP_ECHO_REQUEST): a ping socket of an endpoint of
   NOT's own (no handle: freed once its operation is over); the reply as ReactOS's tcpip gives it:
   ICMP_ECHO_REPLY {IPAddr Address; ULONG Status, RoundTripTime; USHORT DataSize, Reserved (the replies'
   count); PVOID Data (the data at the buffer's end); IP_OPTION_INFORMATION {Ttl, Tos, Flags, OptionsSize;
   OptionsData}} ---- */

#define IP_SUCCESS_ 0
#define IP_REQ_TIMED_OUT_ 11010
#define ECHO_REPLY_SIZE 40
#ifndef IP_RECVERR
#define IP_RECVERR 11
#endif
#ifndef MSG_ERRQUEUE
#define MSG_ERRQUEUE 0x2000
#endif

/* an ICMP error (its type and code, Linux's sock_extended_err's) as IcmpSendEcho's status: IP_DEST_*_UNREACHABLE
   11002-11005, IP_PACKET_TOO_BIG 11009, IP_TTL_EXPIRED_TRANSIT/REASSEM 11013/11014, IP_PARAM_PROB 11015,
   IP_SOURCE_QUENCH 11016; a local error by its errno (no route: the net's; else the host's) */
static uint32_t icmp_status(int origin, int type, int code, int err)
{
    if (origin == 2 /* SO_EE_ORIGIN_ICMP */)
        switch (type) {
        case 3: return code == 0 || code == 6 || code == 11 ? 11002 : code == 2 ? 11004 : code == 3 ? 11005
                     : code == 4 ? 11009 : 11003;
        case 11: return code ? 11014 : 11013;
        case 12: return 11015;
        case 4: return 11016;
        }
    return err == ENETUNREACH ? 11002 : 11003;
}

static void icmp_reply(struct aop *o, uint32_t from, uint32_t status, int ttl, const uint8_t *data, uint32_t n)
{
    uint8_t r[ECHO_REPLY_SIZE] = { 0 };
    uint32_t rtt = (uint32_t)((mono() - (uint64_t)o->sent) / 1000000);
    uint16_t dn = 0, count = status == IP_REQ_TIMED_OUT_ ? 0 : 1;
    uint64_t at = 0;
    if (data && o->outlen > ECHO_REPLY_SIZE) {
        dn = (uint16_t)(n < o->outlen - ECHO_REPLY_SIZE ? n : o->outlen - ECHO_REPLY_SIZE);
        at = o->out + o->outlen - dn;
        poke(o->pid, at, data, dn);
    }
    memcpy(r, &from, 4), memcpy(r + 4, &status, 4), memcpy(r + 8, &rtt, 4);
    memcpy(r + 12, &dn, 2), memcpy(r + 14, &count, 2), memcpy(r + 16, &at, 8);
    r[24] = (uint8_t)ttl;
    poke(o->pid, o->out, r, o->outlen < ECHO_REPLY_SIZE ? o->outlen : ECHO_REPLY_SIZE);
}

static int try_icmp(struct aop *o, uint32_t *st, uint64_t *info)
{
    uint8_t buf[65536], cb[64];
    struct sockaddr_in sa;
    struct iovec iov = { buf, sizeof buf };
    struct msghdr m;
    for (;;) {
        memset(&m, 0, sizeof m);
        m.msg_name = &sa, m.msg_namelen = sizeof sa, m.msg_iov = &iov, m.msg_iovlen = 1;
        m.msg_control = cb, m.msg_controllen = sizeof cb;
        ssize_t r = recvmsg(o->a->fd, &m, MSG_DONTWAIT);
        if (r < 0 && errno == EAGAIN) { /* (an ICMP error about ours: IP_RECVERR's queue) */
            memset(&m, 0, sizeof m);
            m.msg_name = &sa, m.msg_namelen = sizeof sa, m.msg_iov = &iov, m.msg_iovlen = 1;
            m.msg_control = cb, m.msg_controllen = sizeof cb;
            if (recvmsg(o->a->fd, &m, MSG_DONTWAIT | MSG_ERRQUEUE) >= 0)
                for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
                    if (h->cmsg_level != IPPROTO_IP || h->cmsg_type != IP_RECVERR || h->cmsg_len < CMSG_LEN(16))
                        continue;
                    const uint8_t *ee = CMSG_DATA(h);   /* {u32 errno; u8 origin, type, code, pad; u32 info, data},
                                                           then the sender's sockaddr_in */
                    uint32_t eno, from = 0;
                    memcpy(&eno, ee, 4);
                    if (h->cmsg_len >= CMSG_LEN(16 + sizeof(struct sockaddr_in)))
                        memcpy(&from, ee + 16 + 4, 4);
                    icmp_reply(o, from, icmp_status(ee[4], ee[5], ee[6], (int)eno), 0, 0, 0);
                    *st = STATUS_SUCCESS, *info = o->outlen;
                    return 0;
                }
            return 1;                   /* (nothing yet: its timeout ends it) */
        }
        if (r < 0)
            return 1;
        if (r < 8 || buf[0] != 0 /* echo reply */)
            continue;
        int ttl = 64;                   /* (the kernel's own replies': if the TTL does not come with it) */
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == IPPROTO_IP && h->cmsg_type == IP_TTL)
                memcpy(&ttl, CMSG_DATA(h), sizeof ttl);
        icmp_reply(o, sa.sin_addr.s_addr, IP_SUCCESS_, ttl, buf + 8, (uint32_t)r - 8);
        *st = STATUS_SUCCESS, *info = o->outlen;
        return 0;
    }
}

/* ICMP_ECHO_REQUEST {IPAddr Address; ULONG Timeout; USHORT DataOffset, DataSize; UCHAR HasOptions, Ttl, Tos,
   Flags; USHORT OptionsOffset; UCHAR OptionsSize} */
static void icmp_echo(struct call *c, struct afd *dev)
{
    uint32_t inlen = (uint32_t)arg(c, 7);
    uint8_t q[20];
    if (inlen < 20 || peek(c->q.pid, arg(c, 6), q, 20) || (uint32_t)arg(c, 9) < ECHO_REPLY_SIZE) {
        answer(c, 0, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    uint32_t addr, timeout;
    uint16_t doff, dsize;
    memcpy(&addr, q, 4), memcpy(&timeout, q + 4, 4), memcpy(&doff, q + 8, 2), memcpy(&dsize, q + 10, 2);
    if ((uint32_t)doff + dsize > inlen) {
        answer(c, 0, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    uint8_t *pkt = malloc(8 + (size_t)dsize);
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
    struct afd *e = calloc(1, sizeof *e);
    struct aop *o = op_new(c, dev, O_ICMP);
    if (!pkt || fd < 0 || !e || !o || (dsize && peek(c->q.pid, arg(c, 6) + doff, pkt + 8, dsize))) {
        uint32_t st = fd < 0 ? from_errno_net(errno) : !pkt || !e || !o ? STATUS_NO_MEMORY : STATUS_ACCESS_VIOLATION;
        free(pkt);
        free(e);
        if (fd >= 0)
            close(fd);
        answer(c, o, st, 0);
        return;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_IP, IP_RECVTTL, &one, sizeof one);
    setsockopt(fd, IPPROTO_IP, IP_RECVERR, &one, sizeof one);   /* (routers' errors: unreachable, TTL expired) */
    if (q[12] && q[13]) {
        int ttl = q[13];
        setsockopt(fd, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl);
    }
    static uint16_t seq;
    pkt[0] = 8, pkt[1] = 0, pkt[2] = pkt[3] = 0, pkt[4] = pkt[5] = 0;   /* (the id: the ping socket's) */
    seq++;
    pkt[6] = (uint8_t)(seq >> 8), pkt[7] = (uint8_t)seq;
    struct sockaddr_in to = { 0 };
    to.sin_family = AF_INET, to.sin_addr.s_addr = addr;
    e->fd = fd, e->family = AF_INET, e->type = SOCK_DGRAM, e->proto = IPPROTO_ICMP;
    e->next = afds, afds = e;
    o->a = e, o->sent = (size_t)mono();
    o->deadline = mono() + (uint64_t)(timeout ? timeout : 1000) * 1000000;
    if (sendto(fd, pkt, 8 + (size_t)dsize, 0, (struct sockaddr *)&to, sizeof to) < 0) {
        int err = errno;
        free(pkt);
        if (err == ENETUNREACH || err == EHOSTUNREACH || err == EHOSTDOWN) {   /* (no route: told as a reply) */
            icmp_reply(o, addr, icmp_status(0, 0, 0, err), 0, 0, 0);   /* (from: the target, not 0.0.0.0) */
            answer(c, o, STATUS_SUCCESS, ECHO_REPLY_SIZE);
        } else
            answer(c, o, from_errno_net(err), 0);   /* (the endpoint: freed as the sockets are next watched) */
        return;
    }
    free(pkt);
    uint32_t st;
    uint64_t info;
    if (!try_icmp(o, &st, &info)) {
        answer(c, o, st, info);
        return;
    }
    keep(c, o);
}

/* the endpoint's kept operations tried again (its socket ready), then the selects */
static void run(struct afd *a)
{
    for (struct aop *o = ops, *n; o; o = n) {
        n = o->next;
        if (o->a != a)
            continue;
        uint32_t st = 0;
        uint64_t info = 0;
        int more = o->kind == O_RECV ? try_recv(o, &st, &info) : o->kind == O_SEND ? try_send(o, &st, &info)
                 : o->kind == O_LISTEN ? try_listen(o, &st, &info) : o->kind == O_ICMP ? try_icmp(o, &st, &info)
                 : o->kind == O_SUPER_ACCEPT ? try_super_accept(o, &st, &info) : 1;
        if (!more) {
            op_finish(o, st, info);
            n = ops;                    /* (the list changed: from the start; those done are gone) */
        }
    }
    refresh(a);
    select_try_all();
}

/* the sockets to watch: for the events not yet in their state */
int afd_pollfds(struct pollfd *pf, int max)
{
    int n = 0;
    for (struct afd *a = afds, *nx; a; a = nx) {    /* (NOT's own endpoints, their operation over: freed) */
        nx = a->next;
        int busy = a->refs > 0;
        for (struct aop *o = ops; o && !busy; o = o->next)
            busy = o->a == a;
        if (!busy)
            afd_free(a);
    }
    for (struct afd *a = afds; a && n < max; a = a->next) {
        short ev = 0;
        if (a->fd < 0 || (a->state & (EV_DISCONNECT | EV_ABORT | EV_CLOSE)))
            continue;
        if (a->listening)
            ev = a->state & EV_ACCEPT ? 0 : POLLIN;
        else if (a->connecting)
            ev = POLLOUT;
        else if (a->connected || a->type != SOCK_STREAM) {
            int want_send = !(a->state & EV_SEND) && !(a->shut & 2);
            for (struct aop *o = ops; o; o = o->next)
                if (o->a == a && o->kind == O_SEND)
                    want_send = 1;
            ev = (a->state & EV_RECEIVE ? 0 : POLLIN | POLLRDHUP) | (want_send ? POLLOUT : 0);
        }
        if (ev)
            pf[n].fd = a->fd, pf[n].events = ev, pf[n].revents = 0, n++;
    }
    return n;
}

void afd_polled(const struct pollfd *pf, int n)
{
    for (int i = 0; i < n; i++) {
        if (!pf[i].revents)
            continue;
        for (struct afd *a = afds; a; a = a->next)
            if (a->fd == pf[i].fd) {
                refresh(a);
                run(a);
                break;
            }
    }
}

int afd_tick(void)
{
    uint64_t now = mono();
    int ms = -1;
    for (struct aop *o = ops, *n; o; o = n) {
        n = o->next;
        if ((o->kind != O_SELECT && o->kind != O_ICMP) || !o->deadline)
            continue;
        if (o->deadline <= now) {
            uint32_t st = ST_TIMEOUT;
            uint64_t info = ECHO_REPLY_SIZE;
            if (o->kind == O_SELECT)
                try_select(o, 1, &st, &info);
            else
                icmp_reply(o, 0, IP_REQ_TIMED_OUT_, 0, 0, 0);
            op_finish(o, st, info);
            continue;
        }
        uint64_t left = (o->deadline - now + 999999) / 1000000;
        if (ms < 0 || left < (uint64_t)ms)
            ms = left > 100000 ? 100000 : (int)left;
    }
    return ms;
}

int afd_cancel(int pid, struct handle *h)
{
    struct afd *a = afd_of(h);
    int k = 0;
    for (struct aop *o = ops, *n; o; o = n) {
        n = o->next;
        if (o->pid == pid && a && o->a == a) {
            op_finish(o, ST_CANCELLED, 0);
            k++;
        }
    }
    return k;
}

/* ---- the IOCTLs ---- */

static uint32_t sockname(struct afd *a, int peer, uint8_t *ta, size_t *n)
{
    struct sockaddr_storage sa;
    socklen_t salen = sizeof sa;
    memset(&sa, 0, sizeof sa);
    if (a->fd < 0)
        return STATUS_INVALID_PARAMETER;
    if ((peer ? getpeername : getsockname)(a->fd, (struct sockaddr *)&sa, &salen))
        return peer ? ST_INVALID_CONNECTION : from_errno_net(errno);
    *n = sa_to_ta(&sa, salen, ta);
    return STATUS_SUCCESS;
}

static const char *const opname[] = {
    "BIND", "CONNECT", "START_LISTEN", "WAIT_FOR_LISTEN", "ACCEPT", "RECV", "RECV_DATAGRAM", "SEND",
    "SEND_DATAGRAM", "SELECT", "DISCONNECT", "GET_SOCK_NAME", "GET_PEER_NAME", "GET_TDI_HANDLES", "SET_INFO",
    "GET_CONTEXT_SIZE", "GET_CONTEXT", "SET_CONTEXT",
};

/* TDI's IOCTL_TCP_QUERY_INFORMATION_EX (TCP_REQUEST_QUERY_INFORMATION_EX {TDIObjectID {{tei_entity,
   tei_instance}, toi_class, toi_type, toi_id}; ULONG_PTR Context[2]}): the entity list (what wshtcpip's bind
   asks); IOCTL_TCP_SET_INFORMATION_EX: taken (the options wshtcpip sends name no socket) */
/* ---- \Device\Tcp's queries (IOCTL_TCP_QUERY_INFORMATION_EX), as ReactOS's tcpip answers them, from the host's
   network (nt_ipinfo.c): what iphlpapi asks for ipconfig, route, netstat and arp (ticket 0091) ---- */
#define E_GENERIC 0
#define E_IF 0x200
#define E_AT 0x280
#define E_CL_NL 0x301
#define E_ER 0x380
#define E_CO_TL 0x400
#define E_CL_TL 0x401

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

/* the routes NT is shown on an interface: the main table's, and the local table's subnets (lo's 127/8);
   a route on the link has the interface's own address as its gateway, as tcpip's */
static int if_routes(const struct ipinfo *s, const struct ipif *f, uint8_t *out)
{
    uint32_t own = 0;
    for (int j = 0; j < s->naddr; j++)
        if (s->addrs[j].index == f->index) {
            own = s->addrs[j].addr;
            break;
        }
    int n = 0;
    for (int i = 0; i < s->nroute; i++) {
        const struct iproute *r = &s->routes[i];
        int main_ = !r->local && r->type == 1;                          /* RTN_UNICAST */
        int subnet = r->local && r->type == 2 && r->mask != 0xFFFFFFFFu;  /* RTN_LOCAL, not one address */
        if (r->index != f->index || !(main_ || subnet))
            continue;
        if (out) {
            uint8_t *e = out + 52 * n;
            memset(e, 0, 52);
            put32(e, r->dest), put32(e + 4, (uint32_t)f->index), put32(e + 8, r->metric);
            put32(e + 24, r->gw ? r->gw : own), put32(e + 28, r->gw ? 4 : 3), put32(e + 32, 2), put32(e + 40, r->mask);
        }
        n++;
    }
    return n;
}

/* Linux's TCP states (/proc/net/tcp) as MIB_TCP_STATE's */
static uint32_t tcp_mib_state(int st)
{
    static const uint8_t m[12] = { 0, 5, 3, 4, 6, 7, 12, 1, 8, 10, 2, 9 };
    return st > 0 && st < 12 ? m[st] : 1;
}

/* the rows a process last counted (0x101), so that the table it fills next (0x102) never holds more: iphlpapi
   sizes its buffer by the count (a snapshot taken again between the two overflowed it) */
static struct { int pid; int n[2]; } counted[16];

static int *counted_for(int pid)
{
    for (int i = 0; i < 16; i++)
        if (counted[i].pid == pid)
            return counted[i].n;
    static int next;
    int i = next++ % 16;
    counted[i].pid = pid, counted[i].n[0] = counted[i].n[1] = -1;
    return counted[i].n;
}

/* the answer to a query id[] (entity, instance, class, type, id): malloc'd, its size to *n; 0: not known */
static uint8_t *tdi_query(int pid, const uint32_t *id, uint32_t *n)
{
    const struct ipinfo *s = ipinfo_get();
    int shown[IPINFO_MAXIF], ns = ipinfo_shown(s, shown);
    uint32_t ent = id[0], inst = id[1], cls = id[2], type = id[3], what = id[4];
    const struct ipif *f = (ent == E_IF || ent == E_AT || ent == E_CL_NL) && inst < (uint32_t)ns ? &s->ifs[shown[inst]] : 0;
    uint8_t *b;
    *n = 0;
    if (type != 0x100)                  /* INFO_TYPE_PROVIDER */
        return 0;
    if (ent == E_GENERIC && cls == 0x100 && what == 0) {   /* ENTITY_LIST_ID: per interface IF, AT, CL_NL; then the rest */
        b = malloc(8 * (3 * (size_t)ns + 3) + 1);
        if (!b)
            return 0;
        for (int i = 0; i < ns; i++) {
            put32(b + *n, E_IF), put32(b + *n + 4, (uint32_t)i), *n += 8;
            put32(b + *n, E_AT), put32(b + *n + 4, (uint32_t)i), *n += 8;
            put32(b + *n, E_CL_NL), put32(b + *n + 4, (uint32_t)i), *n += 8;
        }
        static const uint32_t rest[3] = { E_CO_TL, E_CL_TL, E_ER };
        for (int i = 0; i < 3; i++)
            put32(b + *n, rest[i]), put32(b + *n + 4, 0), *n += 8;
        return b;
    }
    if (cls == 0x100 && what == 1) {    /* ENTITY_TYPE_ID: what kind it is (AT: always ARP; iphlpapi asks it
                                           of TCP's and UDP's instance numbers too, and lists them only so) */
        uint32_t t = ent == E_AT ? 0x280 : ent == E_IF ? 0x202 : ent == E_CL_NL ? 0x303 : ent == E_CO_TL ? 0x404
                   : ent == E_CL_TL ? 0x403 : ent == E_ER ? 0x380 : 0;
        if (!t || ((ent == E_IF || ent == E_CL_NL) && !f))
            return 0;
        b = malloc(4);
        if (b)
            put32(b, t), *n = 4;
        return b;
    }
    if (cls != 0x200)                   /* INFO_CLASS_PROTOCOL */
        return 0;
    if (ent == E_IF && f && what == 1) {   /* IF_MIB_STATS_ID: the IFEntry */
        char d[40];
        ipinfo_adapter(f, d);
        uint32_t dl = (uint32_t)strlen(d);
        b = calloc(1, 92 + dl + 1);
        if (!b)
            return 0;
        int lo = f->arptype == 772;
        put32(b, (uint32_t)f->index);
        put32(b + 4, lo ? 24 : f->arptype == 1 ? 6 : f->arptype == 801 ? 71 : 1);
        put32(b + 8, f->mtu);
        put32(b + 12, lo ? 10000000u : 1000000000u);
        put32(b + 16, lo ? 0 : (uint32_t)(f->maclen > 8 ? 8 : f->maclen));
        if (!lo)
            memcpy(b + 20, f->mac, f->maclen > 8 ? 8 : (size_t)f->maclen);
        put32(b + 28, f->flags & 1 ? 1 : 2);                  /* IFF_UP: admin up */
        put32(b + 32, f->flags & 0x40 ? 5 : 1);               /* IFF_RUNNING: operational, else non-operational */
        put32(b + 40, (uint32_t)f->rx_bytes), put32(b + 44, (uint32_t)(f->rx_packets - f->rx_mcast));
        put32(b + 48, (uint32_t)f->rx_mcast), put32(b + 52, (uint32_t)f->rx_drop), put32(b + 56, (uint32_t)f->rx_errs);
        put32(b + 64, (uint32_t)f->tx_bytes), put32(b + 68, (uint32_t)f->tx_packets);
        put32(b + 76, (uint32_t)f->tx_drop), put32(b + 80, (uint32_t)f->tx_errs);
        put32(b + 88, dl);                  /* (the NUL after it not counted, as tcpip's) */
        memcpy(b + 92, d, dl + 1);
        *n = 92 + dl + 1;
        return b;
    }
    if (ent == E_CL_NL && f && what == 1) {     /* IP_MIB_STATS_ID: IPSNMPInfo (92 bytes) */
        b = calloc(1, 92);
        if (!b)
            return 0;
        uint32_t na = 0;
        for (int j = 0; j < s->naddr; j++)
            na += s->addrs[j].index == f->index;
        put32(b, 2), put32(b + 4, 64);  /* not forwarding; TTL 64 */
        put32(b + 80, (uint32_t)ns), put32(b + 84, na), put32(b + 88, (uint32_t)if_routes(s, f, 0));
        *n = 92;
        return b;
    }
    if (ent == E_CL_NL && f && what == 0x102) {     /* IP_MIB_ADDRTABLE_ENTRY_ID: its IPAddrEntry rows (24 bytes) */
        b = calloc(1, 24 * (size_t)s->naddr + 1);
        if (!b)
            return 0;
        for (int j = 0; j < s->naddr; j++)
            if (s->addrs[j].index == f->index) {
                uint8_t *e = b + *n;
                put32(e, s->addrs[j].addr), put32(e + 4, (uint32_t)f->index), put32(e + 8, s->addrs[j].mask);
                put32(e + 12, s->addrs[j].bcast), put32(e + 16, 65535);
                *n += 24;
            }
        return b;
    }
    if (ent == E_CL_NL && f && what == 0x101) {     /* IP_MIB_ROUTETABLE_ENTRY_ID: IPRouteEntry rows (52 bytes) */
        int nr = if_routes(s, f, 0);
        b = calloc(1, 52 * (size_t)nr + 1);
        if (b)
            *n = 52u * (uint32_t)if_routes(s, f, b);
        return b;
    }
    if (ent == E_AT && f && what == 0x101) {        /* the ARP table: MIB_IPNETROW (24 bytes) */
        b = calloc(1, 24 * (size_t)s->nneigh + 1);
        if (!b)
            return 0;
        for (int j = 0; j < s->nneigh; j++) {
            const struct ipneigh *g = &s->neighs[j];
            if (g->index != f->index || f->arptype == 772 || (g->state & 0x40 /* NUD_NOARP */))
                continue;
            uint8_t *e = b + *n;
            int ml = g->maclen > 8 ? 8 : g->maclen;
            put32(e, (uint32_t)f->index), put32(e + 4, (uint32_t)ml);
            memcpy(e + 8, g->mac, (size_t)ml);
            put32(e + 16, g->addr);
            put32(e + 20, g->state & 0x80 ? 4 : g->state & 0x21 ? 2 : 3);   /* PERMANENT: static; INCOMPLETE, FAILED: invalid */
            *n += 24;
        }
        return b;
    }
    if ((ent == E_CO_TL || ent == E_CL_TL) && inst == 0 && (what == 0x101 || what == 0x102)) {
        /* the endpoints: MIB_TCPROW (20) or with the owner's pid (24); MIB_UDPROW (8) or with it (12). Ports in
           network order. The owner: not known (0) */
        int udp = ent == E_CL_TL, full = what == 0x102;
        uint32_t sz = (udp ? 8 : 20) + (full ? 4 : 0);
        int *cnt = counted_for(pid), max = full ? cnt[udp] : -1;
        b = calloc(1, sz * (size_t)s->nconn + 1);
        if (!b)
            return 0;
        int rows = 0;
        for (int j = 0; j < s->nconn && (max < 0 || rows < max); j++) {
            const struct ipconn *k = &s->conns[j];
            if (k->udp != udp)
                continue;
            uint8_t *e = b + *n;
            if (udp) {
                put32(e, k->laddr), put32(e + 4, htons(k->lport));
            } else {
                put32(e, tcp_mib_state(k->state)), put32(e + 4, k->laddr), put32(e + 8, htons(k->lport));
                put32(e + 12, k->state == 10 ? 0 : k->raddr), put32(e + 16, k->state == 10 ? 0 : htons(k->rport));
            }
            *n += sz, rows++;
        }
        if (!full)
            cnt[udp] = rows;
        return b;
    }
    return 0;
}

static void tdi_ioctl(struct call *c, struct afd *a)
{
    uint32_t code = (uint32_t)arg(c, 5), inlen = (uint32_t)arg(c, 7), outlen = (uint32_t)arg(c, 9);
    uint32_t id[5] = { 0 };
    if (code == 0x00120000u) {          /* IOCTL_ICMP_ECHO_REQUEST (\Device\Ip's) */
        icmp_echo(c, a);
        return;
    }
    if (code == 0x00128004u) {          /* SET_INFORMATION_EX */
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    if (code != 0x00120003u || inlen < 20 || peek(c->q.pid, arg(c, 6), id, 20)) {
        fprintf(stderr, "not: TDI request %#x: not implemented\n", code);
        answer(c, 0, ST_INVALID_DEVICE_REQUEST, 0);
        return;
    }
    if (verbose)
        fprintf(stderr, "not:   TDI query entity %#x/%u class %#x type %#x id %#x (in %u, out %u)\n", id[0], id[1], id[2],
                id[3], id[4], inlen, outlen);
    uint32_t n = 0;
    uint8_t *b = tdi_query(c->q.pid, id, &n);
    if (b) {
        /* as tcpip's InfoCopyOut: a buffer too small gets nothing, success and the size it needs (tdilib asks
           with none first) */
        if (outlen >= n && n && poke(c->q.pid, arg(c, 8), b, n)) {
            free(b);
            answer(c, 0, STATUS_ACCESS_VIOLATION, 0);
            return;
        }
        free(b);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, n);
        return;
    }
    fprintf(stderr, "not: TDI query entity %#x class %#x type %#x id %#x: not known\n", id[0], id[2], id[3], id[4]);
    answer(c, 0, STATUS_INVALID_PARAMETER, 0);
}

void afd_ioctl(struct call *c, struct handle *h)
{
    if (afd_of(h) && afd_of(h)->tdi) {
        tdi_ioctl(c, afd_of(h));
        return;
    }
    struct afd *a = afd_of(h);
    uint32_t code = (uint32_t)arg(c, 5);
    int op = (int)((code >> 2) & 0x3ff);
    int pid = c->q.pid;
    uint64_t in = arg(c, 6), out = arg(c, 8);
    uint32_t inlen = (uint32_t)arg(c, 7), outlen = (uint32_t)arg(c, 9);
    if (verbose)
        fprintf(stderr, "not:   AFD %s (%d), socket %d\n",
                op < (int)(sizeof opname / sizeof *opname) ? opname[op] : "?", op, a ? a->fd : -1);
    if (!a || (code >> 12) != 0x12) {
        done(c, ST_INVALID_DEVICE_REQUEST);
        return;
    }
    uint8_t b[256];
    if (inlen > sizeof b && op != SELECT && op != SET_CONTEXT)
        inlen = sizeof b;
    if (op != SELECT && op != SET_CONTEXT && inlen && peek(pid, in, b, inlen)) {
        answer(c, 0, STATUS_ACCESS_VIOLATION, 0);
        return;
    }
    int wow = wow_process(c);
    if (wow)                            /* (a 32-bit msafd's: its structures with pointers and handles as x64's) */
        inlen = afd_in64(op, b, inlen);
    switch (op) {
    case BIND: {                        /* AFD_BIND_DATA {ULONG ShareType; TRANSPORT_ADDRESS}: in, and out */
        struct sockaddr_storage sa;
        socklen_t salen;
        if (inlen < 4 || ta_to_sa(b + 4, inlen - 4, &sa, &salen) || a->fd < 0) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        int one = 1;
        if (a->type == SOCK_STREAM || *(uint32_t *)b == 1 /* AFD_SHARE_REUSE */)
            setsockopt(a->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(a->fd, (struct sockaddr *)&sa, salen)) {
            answer(c, 0, from_errno_net(errno), 0);
            return;
        }
        uint8_t o[4 + 8 + sizeof sa];
        size_t n = 0;
        memcpy(o, b, 4);
        sockname(a, 0, o + 4, &n);
        n += 4;
        if (n > outlen)
            n = outlen;
        if (out && n)
            poke(pid, out, o, n);
        if (a->type != SOCK_STREAM)     /* (a datagram socket bound: it can send) */
            refresh(a);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, n);
        return;
    }
    case CONNECT: {                     /* AFD_CONNECT_INFO {BOOLEAN UseSAN; ULONG Root, Unknown; TRANSPORT_ADDRESS} */
        struct sockaddr_storage sa;
        socklen_t salen;
        if (inlen < 12 || ta_to_sa(b + 12, inlen - 12, &sa, &salen) || a->fd < 0) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct aop *o = op_new(c, a, O_CONNECT);
        if (!o) {
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        if (connect(a->fd, (struct sockaddr *)&sa, salen) == 0) {
            a->connected = 1;
            set_ev(a, EV_CONNECT, B_CONNECT, 0);
            refresh(a);
            select_try_all();
            answer(c, o, STATUS_SUCCESS, 0);
            return;
        }
        if (errno == EINPROGRESS) {
            a->connecting = 1;
            a->state &= ~(EV_CONNECT | EV_CONNECT_FAIL);
            keep(c, o);
            return;
        }
        uint32_t st = from_errno_net(errno);
        set_ev(a, EV_CONNECT_FAIL, B_CONNECT, st);
        es_signal(a);
        select_try_all();
        answer(c, o, st, 0);
        return;
    }
    case START_LISTEN: {                /* AFD_LISTEN_DATA {BOOLEAN UseSAN; ULONG Backlog; BOOLEAN ..} */
        uint32_t backlog = inlen >= 8 ? *(uint32_t *)(b + 4) : 5;
        if (a->fd < 0 || listen(a->fd, backlog > 0 && backlog < 4096 ? (int)backlog : 128)) {
            answer(c, 0, a->fd < 0 ? STATUS_INVALID_PARAMETER : from_errno_net(errno), 0);
            return;
        }
        a->listening = 1;
        a->state &= ~(EV_SEND | EV_RECEIVE);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case WAIT_FOR_LISTEN: {
        if (!a->listening) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct aop *o = op_new(c, a, O_LISTEN);
        uint32_t st;
        uint64_t info;
        if (!o) {
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        if (try_listen(o, &st, &info)) {
            keep(c, o);
            return;
        }
        refresh(a);
        answer(c, o, st, info);
        return;
    }
    case ACCEPT: {                      /* AFD_ACCEPT_DATA {ULONG UseSAN, SequenceNumber; HANDLE the new socket} */
        uint32_t seq = inlen >= 16 ? *(uint32_t *)(b + 4) : 0;
        uint64_t nh = inlen >= 16 ? *(uint64_t *)(b + 8) : 0;
        struct afd *t = afd_at(pid, nh);
        struct acc **pp = &a->accq;
        while (*pp && (*pp)->seq != seq)
            pp = &(*pp)->next;
        if (!*pp || !t || t == a) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct acc *x = *pp;
        *pp = x->next;
        if (t->fd >= 0)
            close(t->fd);
        t->fd = x->fd, t->connected = 1, t->connecting = 0, t->listening = 0, t->state = 0;
        free(x);
        a->es_dis &= ~EV_ACCEPT;
        refresh(t);
        refresh(a);
        select_try_all();
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case RECV:
    case RECV_DATAGRAM:
    case SEND:
    case SEND_DATAGRAM: {
        int send_ = op == SEND || op == SEND_DATAGRAM;
        struct aop *o = op_new(c, a, send_ ? O_SEND : O_RECV);
        if (!o) {
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        uint32_t st;
        uint64_t info;
        if (inlen < 20) {
            answer(c, o, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        o->afdflags = *(uint32_t *)(b + 12);
        o->tdiflags = op == SEND_DATAGRAM ? 0 : *(uint32_t *)(b + 16);
        if (op == RECV_DATAGRAM && inlen >= 40)
            o->addr = *(uint64_t *)(b + 24), o->addrlen = *(uint64_t *)(b + 32);
        if (!send_) {                   /* (the buffers' list copied: msafd's is on its stack) */
            uint32_t n = *(uint32_t *)(b + 8);
            o->data = malloc(16 * (size_t)(n ? n : 1));
            if (!o->data || wsabufs(pid, *(uint64_t *)b, n, (uint64_t (*)[2])o->data, &o->len, wow)) {
                answer(c, o, o->data ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY, 0);
                return;
            }
            o->count = (int)n;
        } else {
            uint64_t bufs[64][2], arr = *(uint64_t *)b;
            size_t total;
            uint32_t n = *(uint32_t *)(b + 8);
            struct sockaddr_storage sa;
            socklen_t salen = 0;
            int bad = wsabufs(pid, arr, n, bufs, &total, wow);
            if (bad || total > (64u << 20)) {
                answer(c, o, bad ? STATUS_ACCESS_VIOLATION : STATUS_INVALID_PARAMETER, 0);
                return;
            }
            if (op == SEND_DATAGRAM) {  /* (TdiConnection.RemoteAddressLength at 88, RemoteAddress at 96) */
                uint32_t tl = inlen >= 104 ? *(uint32_t *)(b + 88) : 0;
                uint64_t tp = inlen >= 104 ? *(uint64_t *)(b + 96) : 0;
                uint8_t ta[128];
                if (!tp || tl < 8 || tl > sizeof ta || peek(pid, tp, ta, tl) || ta_to_sa(ta, tl, &sa, &salen)) {
                    answer(c, o, STATUS_INVALID_PARAMETER, 0);
                    return;
                }
            }
            o->data = malloc(total + sizeof sa + 1);
            if (!o->data) {
                answer(c, o, STATUS_NO_MEMORY, 0);
                return;
            }
            size_t k = 0;
            for (uint32_t i = 0; i < n; i++) {
                if (bufs[i][0] && peek(pid, bufs[i][1], o->data + k, bufs[i][0])) {
                    answer(c, o, STATUS_ACCESS_VIOLATION, 0);
                    return;
                }
                k += bufs[i][0];
            }
            o->len = total;
            if (op == SEND_DATAGRAM)
                memcpy(o->data + total, &sa, salen), o->addr = 1, o->addrlen = salen;
        }
        int more = send_ ? try_send(o, &st, &info) : try_recv(o, &st, &info);
        if (more) {
            keep(c, o);
            return;
        }
        refresh(a);
        select_try_all();
        answer(c, o, st, info);
        return;
    }
    case SELECT: {
        uint8_t hd[24];
        if (inlen < 24 || peek(pid, in, hd, 24)) {
            answer(c, 0, inlen < 24 ? STATUS_INVALID_PARAMETER : STATUS_ACCESS_VIOLATION, 0);
            return;
        }
        int64_t timeout;
        uint32_t count;
        uint64_t excl;
        memcpy(&timeout, hd, 8), memcpy(&count, hd + 8, 4), memcpy(&excl, hd + 16, 8);
        uint32_t hs = 24, es = 16;      /* (AFD_POLL_INFO's header, an AFD_HANDLE {SOCKET; Events; Status}) */
        if (wow) {                      /* (i386's: Exclusive at 12, the handles from 16, 12 bytes each) */
            uint32_t e32;
            memcpy(&e32, hd + 12, 4);
            excl = e32, hs = 16, es = 12;
        }
        if (count > 1024 || hs + (uint64_t)es * count > inlen) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct aop *o = op_new(c, a, O_SELECT);
        if (!o || !(o->data = malloc(16 * (size_t)count + 1))) {
            if (o)
                op_free(o);
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        if (!out || outlen < hs + es * count)
            o->out = in;
        o->count = (int)count, o->exclusive = excl != 0;
        if (wow) {                      /* (kept as x64's 16-byte entries) */
            for (uint32_t i = 0; i < count; i++) {
                uint32_t e32[3];
                uint64_t hv;
                if (peek(pid, in + 16 + 12 * (uint64_t)i, e32, 12)) {
                    answer(c, o, STATUS_ACCESS_VIOLATION, 0);
                    return;
                }
                hv = e32[0];
                memcpy(o->data + 16 * i, &hv, 8), memcpy(o->data + 16 * i + 8, &e32[1], 8);
            }
        } else if (peek(pid, in + 24, o->data, 16 * (size_t)count)) {
            answer(c, o, STATUS_ACCESS_VIOLATION, 0);
            return;
        }
        for (uint32_t i = 0; i < count; i++) {
            uint64_t hv;
            memcpy(&hv, o->data + 16 * i, 8);
            struct afd *x = afd_at(pid, hv);
            if (!x)
                continue;
            refresh(x);
            if (o->exclusive)           /* (an exclusive select ends the earlier exclusive ones on its sockets) */
                for (struct aop *p = ops, *n; p; p = n) {
                    n = p->next;
                    if (p->kind != O_SELECT || !p->exclusive || p->pid != pid)
                        continue;
                    for (int j = 0; j < p->count; j++) {
                        uint64_t ph;
                        memcpy(&ph, p->data + 16 * j, 8);
                        if (afd_at(pid, ph) == x) {
                            uint32_t z = 0;
                            for (int m = 0; m < p->count; m++)
                                memcpy(p->data + 16 * m + 8, &z, 4), memcpy(p->data + 16 * m + 12, &z, 4);
                            op_finish(p, ST_CANCELLED, poll_out(p));
                            break;
                        }
                    }
                }
        }
        uint32_t st;
        uint64_t info;
        if (timeout < 0)
            o->deadline = mono() + (uint64_t)(-timeout) * 100;
        if (!try_select(o, timeout == 0, &st, &info)) {
            answer(c, o, st, info);
            return;
        }
        keep(c, o);
        return;
    }
    case DISCONNECT: {                  /* AFD_DISCONNECT_INFO {ULONG DisconnectType; LARGE_INTEGER Timeout} */
        uint32_t how = inlen >= 4 ? *(uint32_t *)b : 3;
        if (a->fd < 0) {
            answer(c, 0, ST_INVALID_CONNECTION, 0);
            return;
        }
        if (how & 4) {                  /* ABORT: a reset */
            struct { int on, secs; } l = { 1, 0 };     /* (struct linger's layout) */
            setsockopt(a->fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
            shutdown(a->fd, SHUT_RDWR);
            a->shut = 3;
        } else {
            int s = (how & 1) && (how & 2) ? SHUT_RDWR : how & 2 ? SHUT_RD : SHUT_WR;
            if (shutdown(a->fd, s) && a->type == SOCK_STREAM) {
                answer(c, 0, from_errno_net(errno), 0);
                return;
            }
            a->shut |= (how & 1 ? 2 : 0) | (how & 2 ? 1 : 0);
        }
        refresh(a);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case GET_SOCK_NAME:
    case GET_PEER_NAME: {
        uint8_t ta[4 + 8 + sizeof(struct sockaddr_storage)] = { 0 };
        size_t n = 0, pre = op == GET_SOCK_NAME ? 4 : 0;   /* (the name: TDI_ADDRESS_INFO {ULONG ActivityCount;
                                                                TRANSPORT_ADDRESS}; the peer's: the address) */
        uint32_t st = sockname(a, op == GET_PEER_NAME, ta + pre, &n);
        n += pre;
        if (!st && n > outlen)
            st = STATUS_BUFFER_TOO_SMALL;
        if (!st && poke(pid, out, ta, n))
            st = STATUS_ACCESS_VIOLATION;
        answer(c, st ? 0 : op_new(c, a, -1), st, st ? 0 : n);
        return;
    }
    case GET_TDI_HANDLES: {
        uint64_t z[2] = { 0, 0 };
        uint32_t zn = wow ? 8 : 16;     /* (two HANDLEs: i386's 4 bytes each) */
        if (out && outlen)
            poke(pid, out, z, outlen < zn ? outlen : zn);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, outlen < zn ? outlen : zn);
        return;
    }
    case GET_INFO:
    case SET_INFO: {                    /* AFD_INFO {ULONG InformationClass; union {ULONG; LARGE_INTEGER;
                                           BOOLEAN} Information (at 8); ULONG Padding} */
        if (inlen < 16) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        uint32_t cls = *(uint32_t *)b;
        uint64_t v = *(uint64_t *)(b + 8);
        int iv = (int)(uint32_t)v;
        socklen_t sl = sizeof iv;
        switch (cls) {
        case 1:                         /* INLINING_MODE */
            if (op == SET_INFO) {
                a->oobinline = (uint8_t)v != 0;
                if (a->fd >= 0)
                    setsockopt(a->fd, SOL_SOCKET, SO_OOBINLINE, &a->oobinline, sizeof a->oobinline);
            } else
                v = (uint64_t)a->oobinline;
            break;
        case 2:                         /* BLOCKING_MODE (TRUE: non-blocking) */
            if (op == SET_INFO)
                a->nonblock = (uint8_t)v != 0;
            else
                v = (uint64_t)a->nonblock;
            break;
        case 4:                         /* SENDS_IN_PROGRESS */
            v = 0;
            for (struct aop *o = ops; o; o = o->next)
                v += o->a == a && o->kind == O_SEND;
            break;
        case 6:                         /* RECEIVE_WINDOW_SIZE */
        case 7: {                       /* SEND_WINDOW_SIZE */
            int so = cls == 6 ? SO_RCVBUF : SO_SNDBUF;
            if (a->fd < 0)
                break;
            if (op == SET_INFO)
                setsockopt(a->fd, SOL_SOCKET, so, &iv, sizeof iv);
            else if (!getsockopt(a->fd, SOL_SOCKET, so, &iv, &sl))
                v = (uint32_t)iv;
            break;
        }
        case 0x10:                      /* GROUP_ID_TYPE */
            v = 0;
            break;
        case 0x11:                      /* RECEIVE_CONTENT_SIZE (FIONREAD) */
            iv = 0;
            if (a->fd >= 0)
                ioctl(a->fd, FIONREAD, &iv);
            v = (uint32_t)iv;
            break;
        default:
            if (verbose)
                fprintf(stderr, "not: AFD info class %#x: not known\n", cls);
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (op == GET_INFO && out && outlen >= 16) {
            memcpy(b + 8, &v, 8);
            poke(pid, out, b, outlen < 24 ? outlen : 24);
        }
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, op == GET_INFO ? 24 : 0);
        return;
    }
    case GET_CONTEXT_SIZE: {
        if (out && outlen >= 4)
            poke(pid, out, &a->ctxlen, 4);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 4);
        return;
    }
    case GET_CONTEXT: {
        uint32_t n = a->ctxlen < outlen ? a->ctxlen : outlen;
        if (!a->ctx) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        if (n && poke(pid, out, a->ctx, n)) {
            answer(c, 0, STATUS_ACCESS_VIOLATION, 0);
            return;
        }
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, n);
        return;
    }
    case SET_CONTEXT: {
        void *x = inlen <= (1u << 16) ? malloc(inlen ? inlen : 1) : 0;
        if (!x || (inlen && peek(pid, in, x, inlen))) {
            free(x);
            answer(c, 0, x ? STATUS_ACCESS_VIOLATION : STATUS_INVALID_PARAMETER, 0);
            return;
        }
        free(a->ctx);
        a->ctx = x, a->ctxlen = inlen;
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case EVENT_SELECT: {                /* AFD_EVENT_SELECT_INFO {HANDLE EventObject; ULONG Events} */
        uint64_t ev = inlen >= 12 ? *(uint64_t *)b : 0;
        uint32_t trig = inlen >= 12 ? *(uint32_t *)(b + 8) : 0;
        if (a->es_ev)
            obj_put(a->es_ev);
        a->es_ev = 0, a->es_trig = 0;
        if (ev && trig) {
            if (!(a->es_ev = event_ref(pid, ev))) {
                answer(c, 0, STATUS_INVALID_HANDLE, 0);
                return;
            }
            a->es_trig = trig;
        }
        refresh(a);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case ENUM_NETWORK_EVENTS: {         /* AFD_ENUM_NETWORK_EVENTS_INFO {HANDLE Event; ULONG PollEvents;
                                           NTSTATUS EventStatus[10]}: the answer in place */
        if (inlen < 52) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        uint64_t ev = *(uint64_t *)b;
        if (ev) {
            struct obj *e = event_ref(pid, ev);
            if (!e) {
                answer(c, 0, STATUS_INVALID_HANDLE, 0);
                return;
            }
            event_obj_set(e, 0);
            obj_put(e);
        }
        refresh(a);
        uint32_t pe = a->state & ~a->es_dis;
        memcpy(b + 8, &pe, 4), memcpy(b + 12, a->st, 40);
        a->es_dis |= a->state & a->es_trig;
        if (wow)                        /* (i386's: the handle 4 bytes) */
            poke(pid, in + 4, b + 8, 44);
        else
            poke(pid, in, b, 52);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case DEFER_ACCEPT: {                /* AFD_DEFER_ACCEPT_DATA {ULONG SequenceNumber; BOOLEAN Reject} */
        uint32_t seq = inlen >= 8 ? *(uint32_t *)b : 0;
        for (struct acc **pp = &a->accq; *pp; pp = &(*pp)->next)
            if ((*pp)->seq == seq) {
                struct acc *x = *pp;
                if (inlen >= 8 && b[4]) {
                    *pp = x->next;
                    close(x->fd);
                    free(x);
                } else
                    x->told = 0;
                break;
            }
        refresh(a);
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);
        return;
    }
    case SET_CONNECT_DATA: case SET_CONNECT_OPTIONS: case SET_DISCONNECT_DATA: case SET_DISCONNECT_OPTIONS:
    case SET_CONNECT_DATA_SIZE: case SET_CONNECT_OPTIONS_SIZE: case SET_DISCONNECT_DATA_SIZE:
    case SET_DISCONNECT_OPTIONS_SIZE:
    case GET_CONNECT_DATA: case GET_CONNECT_OPTIONS: case GET_DISCONNECT_DATA: case GET_DISCONNECT_OPTIONS:
        answer(c, op_new(c, a, -1), STATUS_SUCCESS, 0);        /* (TCP/IP has no connect data) */
        return;
    case SUPER_CONNECT: {               /* AFD_SUPER_CONNECT_INFO {BOOLEAN SanActive; TRANSPORT_ADDRESS} (ConnectEx);
                                           out: the data to send once connected */
        struct sockaddr_storage sa;
        socklen_t salen;
        if (inlen < 12 || ta_to_sa(b + 4, inlen - 4, &sa, &salen) || a->fd < 0) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct aop *o = op_new(c, a, O_CONNECT);
        if (!o) {
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        if (outlen) {                   /* (copied now: the buffer is the caller's till the operation ends) */
            o->data = malloc(outlen), o->len = outlen;
            if (!o->data || peek(pid, out, o->data, outlen)) {
                answer(c, o, o->data ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY, 0);
                return;
            }
        }
        if (connect(a->fd, (struct sockaddr *)&sa, salen) == 0) {
            a->connected = 1;
            set_ev(a, EV_CONNECT, B_CONNECT, 0);
            uint64_t sent = connect_data_sent(o);
            refresh(a);
            select_try_all();
            answer(c, o, STATUS_SUCCESS, sent);
            return;
        }
        if (errno == EINPROGRESS) {
            a->connecting = 1;
            a->state &= ~(EV_CONNECT | EV_CONNECT_FAIL);
            keep(c, o);
            return;
        }
        uint32_t st = from_errno_net(errno);
        set_ev(a, EV_CONNECT_FAIL, B_CONNECT, st);
        es_signal(a);
        select_try_all();
        answer(c, o, st, 0);
        return;
    }
    case SUPER_ACCEPT: {                /* AFD_SUPER_ACCEPT_INFO {BOOLEAN SanActive, FixAddressAlignment; HANDLE
                                           AcceptHandle; ULONG ReceiveDataLength, LocalAddressLength,
                                           RemoteAddressLength} (AcceptEx), on the listener */
        if (!a->listening || inlen < 28) {
            answer(c, 0, STATUS_INVALID_PARAMETER, 0);
            return;
        }
        struct aop *o = op_new(c, a, O_SUPER_ACCEPT);
        if (!o) {
            answer(c, 0, STATUS_NO_MEMORY, 0);
            return;
        }
        memcpy(&o->addr, b + 8, 8);
        o->afdflags = *(uint32_t *)(b + 16), o->tdiflags = *(uint32_t *)(b + 20), o->addrlen = *(uint32_t *)(b + 24);
        uint32_t st;
        uint64_t info;
        if (try_super_accept(o, &st, &info)) {
            keep(c, o);
            return;
        }
        refresh(a);
        select_try_all();
        answer(c, o, st, info);
        return;
    }
    default:
        fprintf(stderr, "not: AFD operation %d: not implemented\n", op);
        answer(c, 0, ST_INVALID_DEVICE_REQUEST, 0);
        return;
    }
}
