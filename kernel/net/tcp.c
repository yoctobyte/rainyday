/* Rainyday: TCP. A plain RFC 793 state machine: the three-way handshake both
   ways, in-order receive (out-of-order segments are dropped and re-ACKed),
   go-back-N retransmission on a timer with exponential backoff, zero-window
   probes, FIN in both directions and TIME-WAIT. No congestion control,
   no window scaling, no SACK: correct, and enough for a LAN or QEMU's
   user-mode network. */
#include <stdint.h>
#include "net.h"
#include "socket.h"
#include "../proc.h"
#include "../fs.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"

enum {
    CLOSED, LISTEN, SYN_SENT, SYN_RCVD, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2,
    CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT,
};

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define SBUF (64 * 1024)
#define RBUF (64 * 1024)
#define MSS_DEFAULT 536
#define MSS_OURS 1460
#define RTO_INIT (HZ)                   /* one second */
#define RTO_MAX (30 * HZ)
#define MAX_RETRIES 10

struct tcb {
    int state;
    uint64_t oow_ack_at;                /* the last ACK for a segment out of the window (oow_ack) */
    uint32_t lip, rip;
    uint16_t lport, rport;
    uint32_t iss, snd_una, snd_nxt, snd_wnd;
    uint32_t irs, rcv_nxt, adv_wnd;
    uint16_t mss;
    uint8_t *sbuf;                      /* bytes from snd_una on: sent-unacked, then unsent */
    uint32_t slen;
    uint8_t *rbuf;                      /* received, not yet read: a ring */
    uint32_t rhead, rlen;
    int fin_wanted, fin_sent, fin_rcvd;
    uint64_t rto_at;                    /* retransmission deadline, 0: idle */
    uint32_t rto;
    int retries;
    uint64_t dead_at;                   /* TIME-WAIT or orphan timeout */
    int err;
    struct socket *sock;                /* NULL once the program closed it */
    struct socket *listener;            /* for a connection from a listen socket */
    struct tcb *qnext;                  /* the listener's accept queue */
    struct tcb *next;
};

static struct tcb *tcbs;
static uint32_t iss_seed = 0x1234567;

struct tcp_hdr {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t off, flags;
    uint16_t wnd, sum, urg;
} __attribute__((packed));

static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static void wake(struct tcb *t)
{
    wakeup(t);
    if (t->sock)
        wakeup(t->sock);
    if (t->listener)
        wakeup(t->listener);
    wakeup(&poll_chan);
}

static uint32_t rbuf_free(struct tcb *t)
{
    return RBUF - t->rlen;
}

static void send_seg(struct tcb *t, uint32_t seq, uint8_t flags, const uint8_t *data, size_t len)
{
    uint8_t seg[sizeof(struct tcp_hdr) + 4 + MSS_OURS];
    struct tcp_hdr *h = (struct tcp_hdr *)seg;
    size_t hl = sizeof *h + ((flags & F_SYN) ? 4 : 0);
    h->sport = htons(t->lport);
    h->dport = htons(t->rport);
    h->seq = htonl(seq);
    h->ack = htonl((flags & F_ACK) ? t->rcv_nxt : 0);
    h->off = (uint8_t)((hl / 4) << 4);
    h->flags = flags;
    uint32_t w = rbuf_free(t);
    if (w > 65535)
        w = 65535;
    t->adv_wnd = w;
    h->wnd = htons((uint16_t)w);
    h->sum = 0;
    h->urg = 0;
    if (flags & F_SYN) {                /* MSS option */
        seg[sizeof *h] = 2;
        seg[sizeof *h + 1] = 4;
        seg[sizeof *h + 2] = MSS_OURS >> 8;
        seg[sizeof *h + 3] = MSS_OURS & 0xFF;
    }
    if (len)
        memcpy(seg + hl, data, len);
    uint32_t src = t->lip ? t->lip : net_src_for(t->rip);
    h->sum = inet_checksum(seg, hl + len, pseudo_sum(src, t->rip, IPPROTO_TCP, (uint16_t)(hl + len)));
    ip_send(src, t->rip, IPPROTO_TCP, seg, hl + len);
}

static void send_rst_for(uint32_t src, uint32_t dst, const struct tcp_hdr *in, size_t datalen)
{
    struct tcb tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.lip = dst;
    tmp.rip = src;
    tmp.lport = ntohs(in->dport);
    tmp.rport = ntohs(in->sport);
    uint8_t flags = F_RST;
    uint32_t seq = 0;
    if (in->flags & F_ACK) {
        seq = ntohl(in->ack);
    } else {
        flags |= F_ACK;
        tmp.rcv_nxt = ntohl(in->seq) + (uint32_t)datalen + ((in->flags & F_SYN) ? 1 : 0) +
                      ((in->flags & F_FIN) ? 1 : 0);
    }
    uint8_t rb[1];
    tmp.rbuf = rb;                      /* rbuf_free: RBUF - 0, unused */
    send_seg(&tmp, seq, flags, 0, 0);
}

static void arm(struct tcb *t)
{
    if (!t->rto_at)
        t->rto_at = ticks + t->rto;
}

/* the ACK RFC 793 sends for a segment out of the window, at most one each
   half second (Linux's tcp_invalid_ratelimit): two ends that each find the
   other out of the window, a connection to itself among them, would
   answer each other for ever (ticket 0022, the audit's C6) */
static void oow_ack(struct tcb *t)
{
    if (t->oow_ack_at && ticks - t->oow_ack_at < HZ / 2)
        return;
    t->oow_ack_at = ticks ? ticks : 1;
    send_seg(t, t->snd_nxt, F_ACK, 0, 0);
}

static struct tcb *tcb_new(void)
{
    struct tcb *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    t->sbuf = kmalloc(SBUF);
    t->rbuf = kmalloc(RBUF);
    if (!t->sbuf || !t->rbuf) {
        kfree(t->sbuf);
        kfree(t->rbuf);
        kfree(t);
        return 0;
    }
    iss_seed = iss_seed * 1103515245 + 12345 + (uint32_t)ticks;
    t->iss = iss_seed;
    t->snd_una = t->snd_nxt = t->iss;
    t->rto = RTO_INIT;
    t->mss = MSS_DEFAULT;
    t->next = tcbs;
    tcbs = t;
    return t;
}

static void tcb_free(struct tcb *t)
{
    for (struct tcb **pp = &tcbs; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    kfree(t->sbuf);
    kfree(t->rbuf);
    kfree(t);
}

/* gone to CLOSED: free it if nobody holds it */
static void to_closed(struct tcb *t)
{
    t->state = CLOSED;
    t->rto_at = 0;
    wake(t);
    if (!t->sock && !t->listener)
        tcb_free(t);
}

/* Send what the window allows, then a FIN if one is wanted. */
static void output(struct tcb *t)
{
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT && t->state != FIN_WAIT_1 &&
        t->state != CLOSING && t->state != LAST_ACK)
        return;
    for (;;) {
        uint32_t inflight = t->snd_nxt - t->snd_una;
        if (t->fin_sent)
            break;
        if (inflight > t->slen)
            break;
        uint32_t unsent = t->slen - inflight;
        if (!unsent)
            break;
        uint32_t room = t->snd_wnd > inflight ? t->snd_wnd - inflight : 0;
        uint32_t n = unsent < room ? unsent : room;
        if (n > t->mss)
            n = t->mss;
        if (!n)
            break;
        uint32_t seq = t->snd_nxt;
        t->snd_nxt += n;
        arm(t);
        send_seg(t, seq, F_ACK | F_PSH, t->sbuf + inflight, n);
    }
    if (t->fin_wanted && !t->fin_sent && t->snd_nxt - t->snd_una == t->slen) {
        uint32_t seq = t->snd_nxt;
        t->snd_nxt++;
        t->fin_sent = 1;
        if (t->state == ESTABLISHED)
            t->state = FIN_WAIT_1;
        else if (t->state == CLOSE_WAIT)
            t->state = LAST_ACK;
        arm(t);
        send_seg(t, seq, F_FIN | F_ACK, 0, 0);
    }
}

static struct tcb *find(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    struct tcb *listen = 0;
    for (struct tcb *t = tcbs; t; t = t->next) {
        if (t->lport != dport)
            continue;
        if (t->state == LISTEN) {
            if (!t->lip || t->lip == dst)
                listen = t;
            continue;
        }
        if (t->rip == src && t->rport == sport && (!t->lip || t->lip == dst))
            return t;
    }
    return listen;
}

static void parse_mss(struct tcb *t, const uint8_t *opt, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t kind = opt[i];
        if (kind == 0)
            break;
        if (kind == 1) {
            i++;
            continue;
        }
        if (i + 1 >= len || opt[i + 1] < 2)
            break;
        if (kind == 2 && opt[i + 1] == 4 && i + 3 < len) {
            uint16_t m = (uint16_t)(opt[i + 2] << 8 | opt[i + 3]);
            t->mss = m < MSS_OURS ? m : MSS_OURS;
        }
        i += opt[i + 1];
    }
}

/* our sent data acknowledged up to ack */
static void take_ack(struct tcb *t, uint32_t ack, uint16_t wnd)
{
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_nxt)) {
        uint32_t acked = ack - t->snd_una;
        uint32_t data = acked;
        if (t->fin_sent && ack == t->snd_nxt)
            data--;                     /* the FIN takes a sequence number */
        if (data > t->slen)
            data = t->slen;
        if (data) {
            memmove(t->sbuf, t->sbuf + data, t->slen - data);
            t->slen -= data;
        }
        t->snd_una = ack;
        t->retries = 0;
        t->rto = RTO_INIT;
        t->rto_at = t->snd_una == t->snd_nxt ? 0 : ticks + t->rto;
        wake(t);
    }
    if (seq_le(t->snd_una, ack))
        t->snd_wnd = wnd;
}

static void enqueue_accept(struct tcb *t)
{
    struct socket *l = t->listener;
    struct tcb **pp = &l->acceptq;
    while (*pp)
        pp = &(*pp)->qnext;
    *pp = t;
    t->qnext = 0;
    wake(t);
}

void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len)
{
    if (len < sizeof(struct tcp_hdr))
        return;
    if (inet_checksum(seg, len, pseudo_sum(src, dst, IPPROTO_TCP, (uint16_t)len)) != 0)
        return;
    const struct tcp_hdr *h = (const struct tcp_hdr *)seg;
    size_t hl = (size_t)(h->off >> 4) * 4;
    if (hl < sizeof *h || hl > len)
        return;
    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    uint8_t flags = h->flags;
    uint16_t wnd = ntohs(h->wnd);
    const uint8_t *data = seg + hl;
    size_t dlen = len - hl;

    struct tcb *t = find(src, sport, dst, dport);
    if (!t || t->state == CLOSED) {
        if (!(flags & F_RST))
            send_rst_for(src, dst, h, dlen);
        return;
    }

    if (t->state == LISTEN) {
        if (flags & F_RST)
            return;
        if (flags & F_ACK) {
            send_rst_for(src, dst, h, dlen);
            return;
        }
        if (!(flags & F_SYN))
            return;
        struct socket *l = t->sock;
        if (!l || l->nq >= l->backlog)
            return;                     /* full: the peer will retry */
        struct tcb *c = tcb_new();
        if (!c)
            return;
        c->state = SYN_RCVD;
        c->lip = dst;
        c->lport = dport;
        c->rip = src;
        c->rport = sport;
        c->irs = seq;
        c->rcv_nxt = seq + 1;
        c->snd_wnd = wnd;
        c->listener = l;
        l->nq++;
        parse_mss(c, seg + sizeof *h, hl - sizeof *h);
        c->snd_nxt = c->iss + 1;        /* before sending: on loopback the reply is immediate */
        arm(c);
        send_seg(c, c->iss, F_SYN | F_ACK, 0, 0);
        return;
    }

    if (t->state == SYN_SENT) {
        if ((flags & F_ACK) && ack != t->iss + 1) {
            if (!(flags & F_RST))
                send_rst_for(src, dst, h, dlen);
            return;
        }
        if (flags & F_RST) {
            if (flags & F_ACK) {
                t->err = ECONNREFUSED;
                to_closed(t);
            }
            return;
        }
        if (!(flags & F_SYN))
            return;
        t->irs = seq;
        t->rcv_nxt = seq + 1;
        parse_mss(t, seg + sizeof *h, hl - sizeof *h);
        if (flags & F_ACK) {
            t->snd_una = ack;
            t->snd_wnd = wnd;
            t->rto_at = 0;
            t->retries = 0;
            t->state = ESTABLISHED;
            send_seg(t, t->snd_nxt, F_ACK, 0, 0);
            wake(t);
            output(t);
        }
        return;
    }

    /* synchronized states: is the segment in the window? Trim what we have */
    if (seq_lt(seq, t->rcv_nxt)) {
        uint32_t dup = t->rcv_nxt - seq;
        if (flags & F_SYN) {
            dup--;
            flags &= (uint8_t)~F_SYN;
            seq++;
        }
        if (dup > dlen) {
            /* entirely old: a retransmission. ACK it (unless RST). */
            if (!(flags & F_RST))
                oow_ack(t);
            return;
        }
        data += dup;
        dlen -= dup;
        seq += dup;
    }
    if (seq != t->rcv_nxt) {            /* ahead of us: out of order, dropped */
        if (!(flags & F_RST))
            oow_ack(t);
        return;
    }
    if (flags & F_RST) {
        if (t->state == SYN_RCVD) {
            if (t->listener)
                t->listener->nq--;
            t->listener = 0;
            to_closed(t);
            return;
        }
        t->err = (t->state == CLOSE_WAIT || t->state == ESTABLISHED) ? ECONNRESET : 0;
        to_closed(t);
        return;
    }
    if (flags & F_SYN) {                /* a SYN in the window: the peer is confused */
        send_rst_for(src, dst, h, dlen);
        t->err = ECONNRESET;
        to_closed(t);
        return;
    }
    if (!(flags & F_ACK))
        return;

    if (t->state == SYN_RCVD) {
        if (ack != t->iss + 1) {
            send_rst_for(src, dst, h, dlen);
            return;
        }
        t->snd_una = ack;
        t->snd_wnd = wnd;
        t->rto_at = 0;
        t->retries = 0;
        t->state = ESTABLISHED;
        enqueue_accept(t);
    }

    take_ack(t, ack, wnd);
    int fin_acked = t->fin_sent && t->snd_una == t->snd_nxt;
    switch (t->state) {
    case FIN_WAIT_1:
        if (fin_acked) {
            t->state = FIN_WAIT_2;
            if (!t->sock)
                t->dead_at = ticks + 60 * HZ;   /* an orphan waits a minute for the peer */
        }
        break;
    case CLOSING:
        if (fin_acked) {
            t->state = TIME_WAIT;
            t->dead_at = ticks + 2 * HZ;
        }
        break;
    case LAST_ACK:
        if (fin_acked) {
            to_closed(t);
            return;
        }
        break;
    }

    int need_ack = 0;
    if (dlen && (t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2)) {
        uint32_t n = rbuf_free(t);
        if (n > dlen)
            n = (uint32_t)dlen;
        for (uint32_t i = 0; i < n; i++)
            t->rbuf[(t->rhead + t->rlen + i) % RBUF] = data[i];
        t->rlen += n;
        t->rcv_nxt += n;
        if (n < dlen)
            flags &= (uint8_t)~F_FIN;   /* the FIN comes after what we dropped */
        need_ack = 1;
        wake(t);
    } else if (dlen) {
        need_ack = 1;
    }
    if ((flags & F_FIN) && seq + (uint32_t)dlen == t->rcv_nxt - 0) {
        t->rcv_nxt++;
        t->fin_rcvd = 1;
        need_ack = 1;
        switch (t->state) {
        case ESTABLISHED:
            t->state = CLOSE_WAIT;
            break;
        case FIN_WAIT_1:
            if (fin_acked) {
                t->state = TIME_WAIT;
                t->dead_at = ticks + 2 * HZ;
            } else {
                t->state = CLOSING;
            }
            break;
        case FIN_WAIT_2:
            t->state = TIME_WAIT;
            t->dead_at = ticks + 2 * HZ;
            break;
        }
        wake(t);
    }
    if (need_ack)
        send_seg(t, t->snd_nxt, F_ACK, 0, 0);
    output(t);
}

void tcp_timer(void)
{
    struct tcb *t = tcbs;
    while (t) {
        struct tcb *next = t->next;
        if (t->dead_at && ticks >= t->dead_at &&
            (t->state == TIME_WAIT || (t->state == FIN_WAIT_2 && !t->sock))) {
            to_closed(t);
        } else if (t->rto_at && ticks >= t->rto_at) {
            t->rto_at = 0;
            if (++t->retries > MAX_RETRIES) {
                t->err = ETIMEDOUT;
                if (t->state == SYN_RCVD && t->listener) {
                    t->listener->nq--;
                    t->listener = 0;
                }
                to_closed(t);
            } else {
                t->rto = t->rto * 2 > RTO_MAX ? RTO_MAX : t->rto * 2;
                if (t->state == SYN_SENT) {
                    send_seg(t, t->iss, F_SYN, 0, 0);
                    arm(t);
                } else if (t->state == SYN_RCVD) {
                    send_seg(t, t->iss, F_SYN | F_ACK, 0, 0);
                    arm(t);
                } else {
                    /* go back to the oldest unacknowledged byte */
                    t->snd_nxt = t->snd_una;
                    if (t->fin_sent) {
                        t->fin_sent = 0;
                        if (t->state == FIN_WAIT_1)
                            t->state = ESTABLISHED;
                        else if (t->state == LAST_ACK)
                            t->state = CLOSE_WAIT;
                        else if (t->state == CLOSING)
                            t->state = CLOSE_WAIT;   /* resend; the FIN state returns */
                    }
                    uint32_t w = t->snd_wnd;
                    if (!w && t->slen)
                        t->snd_wnd = 1;         /* a zero-window probe */
                    output(t);
                    t->snd_wnd = w ? t->snd_wnd : 0;
                    arm(t);
                }
            }
        } else if (!t->rto_at && t->slen > t->snd_nxt - t->snd_una && t->snd_wnd == 0 &&
                   (t->state == ESTABLISHED || t->state == CLOSE_WAIT)) {
            t->rto_at = ticks + t->rto;         /* probe the closed window later */
        }
        t = next;
    }
}

/* ---- the socket side ---- */

uint16_t ephemeral_port(int type)
{
    static uint16_t next = 49152;
    for (int tries = 0; tries < 16384; tries++) {
        uint16_t p = next++;
        if (next == 0 || next < 49152)
            next = 49152;
        int used = 0;
        if (type == SOCK_STREAM) {
            for (struct tcb *t = tcbs; t; t = t->next)
                if (t->lport == p)
                    used = 1;
        }
        if (!used)
            return p;
    }
    return 0;
}

int tcp_connect(struct socket *s, uint32_t ip, uint16_t port, int nonblock)
{
    if (s->tcb) {
        if (s->tcb->state == SYN_SENT)
            return -EALREADY;
        return s->tcb->state == ESTABLISHED ? -EISCONN : -ECONNREFUSED;
    }
    if ((ip >> 24) == 127 ? !loopback_ok() : !net_src_for(ip))
        return -ENETUNREACH;
    struct tcb *t = tcb_new();
    if (!t)
        return -ENOMEM;
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_STREAM);
    t->lport = s->lport;
    t->lip = net_src_for(ip);
    t->rip = ip;
    t->rport = port;
    t->sock = s;
    t->state = SYN_SENT;
    s->tcb = t;
    s->lip = t->lip;
    s->rip = ip;
    s->rport = port;
    t->snd_nxt = t->iss + 1;            /* before sending: on loopback the reply is immediate */
    arm(t);
    send_seg(t, t->iss, F_SYN, 0, 0);
    if (nonblock)
        return -EINPROGRESS;
    while (t->state == SYN_SENT)
        if (sleep_on(t) < 0)
            return -EINTR;
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT) {
        int e = t->err ? t->err : ECONNREFUSED;
        t->err = 0;
        return -e;
    }
    s->connected = 1;
    return 0;
}

int tcp_listen(struct socket *s, int backlog)
{
    if (s->tcb && s->tcb->state != LISTEN)
        return -EINVAL;
    if (backlog < 1)
        backlog = 1;
    if (backlog > 128)
        backlog = 128;
    s->backlog = backlog;
    if (s->tcb)
        return 0;
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_STREAM);
    for (struct tcb *o = tcbs; o; o = o->next)
        if (o->state == LISTEN && o->lport == s->lport && (o->lip == s->lip || !o->lip || !s->lip))
            return -EADDRINUSE;
    struct tcb *t = tcb_new();
    if (!t)
        return -ENOMEM;
    t->state = LISTEN;
    t->lip = s->lip;
    t->lport = s->lport;
    t->sock = s;
    s->tcb = t;
    s->listening = 1;
    return 0;
}

struct tcb *tcp_accept(struct socket *s, int nonblock, int *err)
{
    if (!s->listening) {
        *err = EINVAL;
        return 0;
    }
    while (!s->acceptq) {
        if (nonblock) {
            *err = EAGAIN;
            return 0;
        }
        if (sleep_on(s) < 0) {
            *err = EINTR;
            return 0;
        }
    }
    struct tcb *t = s->acceptq;
    s->acceptq = t->qnext;
    s->nq--;
    t->qnext = 0;
    t->listener = 0;
    return t;
}

void tcp_attach(struct tcb *t, struct socket *s)
{
    t->sock = s;
    s->tcb = t;
    s->lip = t->lip;
    s->lport = t->lport;
    s->rip = t->rip;
    s->rport = t->rport;
    s->connected = 1;
}

/* the connection's state as /proc/net/tcp numbers it (Linux's TCP_*) */
int tcp_state_code(struct tcb *t)
{
    static const uint8_t code[] = {
        [CLOSED] = 7, [LISTEN] = 10, [SYN_SENT] = 2, [SYN_RCVD] = 3, [ESTABLISHED] = 1,
        [FIN_WAIT_1] = 4, [FIN_WAIT_2] = 5, [CLOSE_WAIT] = 8, [CLOSING] = 11,
        [LAST_ACK] = 9, [TIME_WAIT] = 6,
    };
    return t->state >= 0 && t->state <= TIME_WAIT ? code[t->state] : 7;
}

void tcp_endpoints(struct tcb *t, uint32_t *lip, uint16_t *lport, uint32_t *rip, uint16_t *rport)
{
    *lip = t->lip;
    *lport = t->lport;
    *rip = t->rip;
    *rport = t->rport;
}

long tcp_send(struct socket *s, const char *buf, uint64_t n, int nonblock)
{
    struct tcb *t = s->tcb;
    if (!t || t->state == SYN_SENT || t->state == LISTEN)
        return t && t->state == SYN_SENT ? -EAGAIN : -ENOTCONN;
    uint64_t done = 0;
    while (done < n) {
        if (t->err) {
            int e = t->err;
            t->err = 0;
            return done ? (long)done : -e;
        }
        if ((t->state != ESTABLISHED && t->state != CLOSE_WAIT) || t->fin_wanted || s->shut_wr) {
            signal_send(current, SIGPIPE);
            return done ? (long)done : -EPIPE;
        }
        uint32_t room = SBUF - t->slen;
        if (!room) {
            if (nonblock)
                return done ? (long)done : -EAGAIN;
            if (sleep_on(t) < 0)
                return done ? (long)done : -EINTR;
            continue;
        }
        /* the user's bytes into the kernel first: the read may sleep, and
           another sender fill the buffer, or acks drain it, meanwhile; the
           room is looked at again after (ticket 0023) */
        char tmp[1024];
        uint32_t k = n - done < room ? (uint32_t)(n - done) : room;
        if (k > sizeof tmp)
            k = sizeof tmp;
        memcpy(tmp, buf + done, k);
        if (SBUF - t->slen < k || (t->state != ESTABLISHED && t->state != CLOSE_WAIT) || t->err)
            continue;
        memcpy(t->sbuf + t->slen, tmp, k);
        t->slen += k;
        done += k;
        output(t);
    }
    return (long)done;
}

long tcp_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek)
{
    struct tcb *t = s->tcb;
    if (!t || t->state == LISTEN)
        return -ENOTCONN;
    while (!t->rlen) {
        if (t->err) {
            int e = t->err;
            t->err = 0;
            return -e;
        }
        if (t->fin_rcvd || t->state == CLOSED || s->shut_rd)
            return 0;
        if (t->state == SYN_SENT && nonblock)
            return -EAGAIN;
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(t) < 0)
            return -EINTR;
    }
    uint32_t k = n < t->rlen ? (uint32_t)n : t->rlen;
    for (uint32_t i = 0; i < k; i++)
        buf[i] = (char)t->rbuf[(t->rhead + i) % RBUF];
    if (!peek) {
        uint32_t before = t->adv_wnd;
        t->rhead = (t->rhead + k) % RBUF;
        t->rlen -= k;
        /* the window opened noticeably: tell the peer */
        if (before < RBUF / 4 && rbuf_free(t) >= RBUF / 2 && t->state != CLOSED)
            send_seg(t, t->snd_nxt, F_ACK, 0, 0);
    }
    return (long)k;
}

void tcp_shutdown(struct socket *s, int how)
{
    struct tcb *t = s->tcb;
    if (how == 0 || how == 2)
        s->shut_rd = 1;
    if ((how == 1 || how == 2) && t && !t->fin_wanted) {
        s->shut_wr = 1;
        t->fin_wanted = 1;
        output(t);
    }
    if (t)
        wake(t);
}

void tcp_close(struct socket *s)
{
    struct tcb *t = s->tcb;
    s->tcb = 0;
    /* connections nobody accepted */
    while (s->acceptq) {
        struct tcb *c = s->acceptq;
        s->acceptq = c->qnext;
        c->listener = 0;
        send_seg(c, c->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(c);
    }
    for (struct tcb *c = tcbs; c; c = c->next)
        if (c->listener == s)
            c->listener = 0;            /* half-open: they will time out */
    if (!t)
        return;
    t->sock = 0;
    switch (t->state) {
    case LISTEN:
    case SYN_SENT:
    case CLOSED:
        to_closed(t);
        return;
    case ESTABLISHED:
    case CLOSE_WAIT:
        if (t->rlen) {                  /* unread data: abort, as Linux does */
            send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
            to_closed(t);
            return;
        }
        t->fin_wanted = 1;
        output(t);
        return;
    case FIN_WAIT_2:
        t->dead_at = ticks + 60 * HZ;
        return;
    default:
        return;                         /* finishing on its own */
    }
}

int tcp_error(struct socket *s)
{
    struct tcb *t = s->tcb;
    if (!t || !t->err)
        return 0;
    int e = t->err;
    t->err = 0;
    return e;
}

int tcp_poll(struct socket *s)
{
    struct tcb *t = s->tcb;
    int ev = 0;
    if (s->listening)
        return s->acceptq ? POLLIN : 0;
    if (!t)
        return POLLOUT | POLLHUP;
    if (t->rlen || t->fin_rcvd || s->shut_rd)
        ev |= POLLIN;
    if (t->err)
        ev |= POLLERR;
    if (t->state == CLOSED)
        ev |= POLLHUP | POLLIN;
    if ((t->state == ESTABLISHED || t->state == CLOSE_WAIT) && t->slen < SBUF)
        ev |= POLLOUT;
    return ev;
}
