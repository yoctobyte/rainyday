/* Rainyday: TCP. A plain RFC 793 state machine: the three-way handshake both
   ways, what comes past a gap kept (a FIN too) and each such segment
   ACKed at once (of a stream every second one: ack_now), go-back-N retransmission on a timer with exponential
   backoff, zero-window probes, FIN in both directions and TIME-WAIT. The timer from the measured
   round trip (RFC 6298, Karn's rule; 200 ms at least, as Linux), a fast
   retransmit of the first lost segment on the third duplicate ACK, the
   sender's side of silly window avoidance (RFC 1122: no segment smaller
   than an MSS because the window is, while data is in flight), and a frame
   the card had no room for sent again at the next tick (ticket 0081: on a
   gigabit link each loss cost a second before). Window scaling (RFC 7323)
   with 256 KiB buffers each way, and Reno's congestion control (RFC 5681:
   slow start from ten segments, halved on a fast retransmit, one segment
   after a timeout): a 64 KiB window held a gigabit sender back as soon as
   the round trip grew past half a millisecond (ticket 0081). Selective
   acknowledgement (RFC 2018, 6675) and a probe before the timer (as RFC
   8985's; ticket 0164): with losses most of the time went by waiting for
   it. No timestamps, no RACK, no telling of duplicates (RFC 2883).

   Against a peer that is not one (ticket 0025): initial sequence numbers
   are RFC 6528's (a keyed hash of the address pair plus a clock); a RST
   resets only at the exact sequence number, and a RST or SYN elsewhere in
   the window, or an ACK of what was never sent, gets RFC 5961's challenge
   ACK; a half-open connection has no buffers (they come with the
   handshake's last ACK) and past the listener's backlog SYN cookies stand
   in for it; RSTs to other hosts are rate limited. */
#include <stdint.h>
#include "net.h"
#include "../uaccess.h"
#include "socket.h"
#include "../cgroup.h"
#include "../proc.h"
#include "../fs.h"
#include "../mm.h"
#include "../errno.h"
#include "asm/layout.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../random.h"
#include "../ns.h"
#include "asm/clock.h"

enum {
    CLOSED, LISTEN, SYN_SENT, SYN_RCVD, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2,
    CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT,
};

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#ifndef ARCH_TCP_BUF
#define ARCH_TCP_BUF (256 * 1024)
#endif
#define SBUF ARCH_TCP_BUF               /* a ring, at most: sent-unacked, then unsent */
#define RBUF ARCH_TCP_BUF               /* a ring, at most: received, not yet read; the window we offer */
#define RING_MIN (16 * 1024)            /* a ring's size at first; RING_STEP times as big when that is too small */
#define RING_STEP 4
#define RING_GROWS 2                    /* so many times at most */
_Static_assert(RING_MIN * RING_STEP * RING_STEP >= ARCH_TCP_BUF && !(ARCH_TCP_BUF & (ARCH_TCP_BUF - 1)), "the rings");
#define RCV_WSCALE 3                    /* RBUF >> 3 fits the 16-bit window field */
_Static_assert((RBUF >> RCV_WSCALE) <= 65535, "the window field");
#define MSS_DEFAULT 536
#define MSS_OURS 1460
/* ...and to ourselves (Linux: 65483): an eighth of the ring, so that the
   window holds a few, and a datagram's room (the profile's) */
#define MSS_LOCAL (SBUF / 8 - 128 < NET_DGRAM - 128 ? SBUF / 8 - 128 : NET_DGRAM - 128)
#define RTO_INIT (HZ)                   /* one second */
#define RTO_MAX (30 * HZ)
#define RTO_MIN (HZ / 5)                /* 200 ms (Linux's TCP_RTO_MIN) */
#define MAX_RETRIES 10
#define DELACK (HZ / 25)                /* 40 ms: an ACK held back goes by then (Linux's TCP_DELACK_MIN) */
#define QUICK 16                        /* segments answered at once before any is held back (Linux's TCP_MAX_QUICKACKS) */
#define MSS_MIN 88                      /* a peer's smaller MSS is raised to it (Linux's TCP_MIN_MSS) */
/* the most a segment to rip may carry: MSS_OURS, less on a device of a
   smaller MTU (a VPN's) */
#define ACC4 1
#define ACC6 2
struct tcb;
static uint16_t mss_to6(const uint8_t *rip6, int scope)
{
    uint8_t hop[16];
    int err;
    int m = route_mtu(ip6_route(rip6, scope, hop, &err)) - 60;
    if (in6_eq(rip6, in6_loopback) || ip6_is_ours(rip6))
        return MSS_LOCAL > MSS_OURS ? MSS_LOCAL : MSS_OURS;
    int pm = ip6_pmtu(rip6);
    if (pm && pm - 60 < m)
        m = pm - 60;
    return (uint16_t)(m < MSS_OURS ? m : MSS_OURS);
}

/* an IPv6 address folded to 32 bits (keyed: the ISN's and cookies' input; 0 stays 0) */
static uint32_t fold6(const uint8_t *a)
{
    if (in6_is_any(a))
        return 0;
    uint64_t x, y;
    memcpy(&x, a, 8);
    memcpy(&y, a + 8, 8);
    return (uint32_t)net_hash(x, y, 0x66) | 1;
}

/* the IPv6 segment being received (tcp6_rx), else on 0 */
static struct {
    int on, iif;
    const uint8_t *src, *dst;
} rx6;

static uint16_t mss_to(uint32_t rip)
{
    uint32_t hop;
    int m = route_mtu(net_route(rip, &hop)) - 40;
    if ((rip >> 24) == 127 || net_is_ours(rip))
        return MSS_LOCAL > MSS_OURS ? MSS_LOCAL : MSS_OURS;
    return (uint16_t)(m < MSS_OURS ? m : MSS_OURS);
}
#define MAX_WINDOW 65535                /* the largest window field */

#define AHEAD_MAX 16
#define SACKED_MAX 32
#define SEND_PIECE 65536               /* a write goes into the ring in pieces of so much */
#define LOSS_FAST 1
#define LOSS_TIMEOUT 2
#define UNDO_ARMED 1
#define UNDO_SENT 2

struct tcb {
    int state;
    /* IPv6 (0165): v6, the connection is over IPv6: lip6/rip6 are its
       addresses (lip/rip then a keyed fold of them, for the ISN and the
       cookies alone, never compared as IPv4). A listener's acc: the
       families it takes (ACC4, ACC6). scope: a link-local peer's interface */
    uint8_t v6, acc;
    uint8_t lip6[16], rip6[16];
    int scope;
    uint64_t oow_ack_at;                /* the last ACK for a segment out of the window (oow_ack) */
    uint32_t lip, rip;
    uint16_t lport, rport;
    uint32_t iss, snd_una, snd_nxt, snd_wnd;
    uint32_t snd_max;                   /* the highest snd_nxt has been (go-back-N lowers it) */
    uint32_t irs, rcv_nxt, adv_wnd;
    /* delayed ACKs (RFC 1122 4.2.3.2; ack_now): told last, up to there;
       one held back until ack_at; so many segments more are told of at once */
    uint32_t acked_to;
    uint64_t ack_at;
    int quick;
    uint16_t mss;
    int nsyn;                           /* LISTEN: half-open connections (SYN_RCVD) */
    uint64_t orphan_until;              /* closed by its program and still finishing: aborted then */
    uint64_t cookie_step;               /* LISTEN: cookie_count() + 1 when it last sent a cookie (0: never) */
    uint8_t *sbuf;                      /* bytes from snd_una on: sent-unacked, then unsent,
                                           a ring from shead; with rbuf, 0 while half-open */
    uint32_t shead, slen, scap;         /* (scap, rcap: the ring's size, a power of two; ring_room) */
    uint8_t ws_offer;                   /* our SYN or SYN-ACK carries the window scale option */
    uint8_t snd_wscale, rcv_wscale;     /* the peer's windows << snd_wscale; ours >> rcv_wscale */
    uint32_t cwnd, ssthresh;            /* Reno's congestion window (0: not started) and threshold */
    int loss;                           /* being made good (NewReno, RFC 6582): LOSS_FAST, by duplicate ACKs; LOSS_TIMEOUT */
    uint32_t recover;                   /* ... until all sent when it was seen is acknowledged */
    uint8_t *rbuf;                      /* received, not yet read: a ring */
    uint32_t rhead, rlen, rcap;
    uint8_t *rold[RING_GROWS];          /* rbuf before it grew: who copies out of it still does (copy_end) */
    uint64_t taken;                     /* bytes read so far, and */
    int copying;                        /* who copies between a ring and a user now: the rings stay (tcp_recv_user, send_from) */
    int writing, writers;               /* one copies into sbuf; so many wait for it */
    struct span { uint32_t from, to; } ahead[AHEAD_MAX];    /* received past a gap, in rbuf at their places: sorted, apart */
    int nahead;
    /* selective acknowledgement (RFC 2018, 6675): both ends' SYNs offered it */
    uint8_t sack_offer, sack_ok;        /* ours carries the option; both did */
    struct span dup;                    /* came twice: told of in the next ACK, once (RFC 2883); from == to: nothing */
    uint32_t late[4];                   /* where the last segments past a gap began, the newest first: told in this order */
    struct span sacked[SACKED_MAX];     /* sent, and the peer has them past a gap: sorted, apart, all past snd_una */
    int nsacked;
    uint32_t high_rxt;                  /* LOSS_FAST: sent again up to here */
    uint32_t rxt_mark;                  /* snd_max when snd_una's segment went again: later data arrived, that was lost too */
    /* a loss that was none (undo): the window as it was before; so many
       bytes sent again since that the peer has not told it had already */
    uint8_t undo;                       /* 0: nothing to take back; UNDO_ARMED; UNDO_SENT: something went again */
    uint32_t undo_from, undo_cwnd, undo_ssthresh;
    int64_t undo_left;
    uint32_t dsacks;                    /* blocks heard of what came twice */
    int fin_wanted, fin_sent, fin_rcvd;
    uint8_t fin_ahead;                  /* the peer's FIN came past a gap: it is at fin_at */
    uint32_t fin_at;
    /* a probe before the timer (probe; RFC 8985's PTO) */
    uint8_t probed;                     /* one went, and nothing was heard since */
    uint8_t tlp;                        /* it was of the last segment, snd_max then tlp_end: did it make a loss good? */
    uint32_t tlp_end;
    uint64_t moved_at;                  /* an ACK last told something new (ticks) */
    uint64_t rto_at;                    /* retransmission deadline, 0: idle */
    uint32_t rto;
    uint32_t rto_base;                  /* the timer from the round trip, before backoff */
    uint32_t srtt8, rttvar4;            /* the smoothed round trip (ticks, x8) and its variance (x4); 0: none yet */
    uint32_t rtt_seq;                   /* a segment being timed: its end */
    uint64_t rtt_at;                    /* sent then */
    int rtt_on;
    int dupacks;
    int out_blocked;                    /* the card had no room: output again at the next tick */
    int retries;
    int soft_err;                       /* an ICMP error not fatal by itself: told if the retries end (0093) */
    uint64_t dead_at;                   /* TIME-WAIT or orphan timeout */
    int err;
    struct socket *sock;                /* NULL once the program closed it */
    struct socket *listener;            /* for a connection from a listen socket */
    struct tcb *qnext;                  /* the listener's accept queue */
    struct tcb *next;
    /* its socket's options (tcp_opts_changed; a listener's connections get its): kept past the socket's close */
    uint8_t ttl, tos;                   /* (0: the default) */
    int oif, maxseg, syncnt;            /* SO_BINDTODEVICE, TCP_MAXSEG, TCP_SYNCNT */
    uint32_t uid;                       /* its socket's maker (ip rule uidrange) */
    uint8_t sock6;                      /* its socket is (was) AF_INET6: in /proc/net/tcp6 */
    uint32_t user_timeout;              /* TCP_USER_TIMEOUT, in ticks */
    uint64_t stuck_since;               /* the oldest byte not acknowledged waits since then, or since the last progress */
    uint64_t heard_at, probed_at;       /* SO_KEEPALIVE: the peer last heard, the last probe */
    int probes;
    struct ns *net;                     /* its network namespace (held, unless loose) */
    int loose;                          /* over but for a wait, its program gone: does not hold it (as Linux's timewait sockets) */
    struct cgroup *cg;                  /* its socket's or listener's cgroup (held; 0206) */
    int closing;                        /* its program is in close, waiting (tcp_linger): nobody reads it any more */
    /* what TCP_INFO tells (tcp_info) */
    uint64_t syn_ns, rtt_ns;            /* the SYN, the segment being timed: sent then (clock_ns) */
    uint32_t srtt_us, rttvar_us, min_rtt_us;
    uint32_t segs_out, segs_in, data_segs_out, data_segs_in, resent, ooo;
    uint16_t rcv_mss;
    uint64_t bytes_out, bytes_resent, bytes_acked, bytes_in;
    uint64_t data_out_at, data_in_at, ack_in_at;        /* (ticks) */
};

static struct tcb *tcbs;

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
    sock_poll_wake(t->sock);
    sock_poll_wake(t->listener);
}

static uint32_t rbuf_free(struct tcb *t)
{
    return RBUF - t->rlen;
}

/* n bytes of the send ring from off (bytes past snd_una) into dst */
static void sbuf_get(struct tcb *t, uint32_t off, uint8_t *dst, uint32_t n)
{
    uint32_t at = (t->shead + off) & (t->scap - 1), k = t->scap - at < n ? t->scap - at : n;
    memcpy(dst, t->sbuf + at, k);
    memcpy(dst + k, t->sbuf, n - k);
}

/* n bytes into a ring from at on */
static void ring_put(uint8_t *ring, uint32_t cap, uint32_t at, const uint8_t *src, uint32_t n)
{
    uint32_t k;
    at &= cap - 1;
    k = cap - at < n ? cap - at : n;
    memcpy(ring + at, src, k);
    memcpy(ring, src + k, n - k);
}

/* A ring with room for need bytes (no more than max) from its head on, the
   used ones there kept: a bigger one if this is too small. Both ends of a
   connection start with small ones: most never need more, and 256 KiB each
   way were 1 MiB a connection over lo, mapped page by page. The one before,
   for the caller to free; or 0: as it is (without memory too: see cap) */
static uint8_t *ring_room(uint8_t **ring, uint32_t *head, uint32_t *cap, uint32_t used, uint32_t need, uint32_t max)
{
    uint32_t size = *cap;
    if (need <= size || !*ring)
        return 0;
    while (size < need)
        size *= RING_STEP;
    if (size > max)
        size = max;
    uint8_t *was = *ring, *now = kmalloc(size);
    if (!now)
        return 0;
    uint32_t k = *cap - *head < used ? *cap - *head : used;
    memcpy(now, was + *head, k);
    memcpy(now + k, was, used - k);
    *ring = now;
    *head = 0;
    *cap = size;
    return was;
}

/* the same for what is received, up to need bytes past rhead: 1, or 0
   without memory (what does not fit is dropped then: it is sent again) */
static int rbuf_room(struct tcb *t, uint32_t need)
{
    uint32_t used = t->rlen;
    if (t->nahead)
        used += t->ahead[t->nahead - 1].to - t->rcv_nxt;
    uint8_t *was = ring_room(&t->rbuf, &t->rhead, &t->rcap, used, need, RBUF);
    if (was && t->copying) {            /* (a reader asleep in its copy: what it reads stays) */
        int i = 0;
        while (t->rold[i])
            i++;
        t->rold[i] = was;
    } else {
        kfree(was);
    }
    return need <= t->rcap;
}

/* one that slept over t's rings, or waited, is through */
static void copy_end(struct tcb *t)
{
    if (--t->copying)
        return;
    for (int i = 0; i < RING_GROWS; i++) {
        kfree(t->rold[i]);
        t->rold[i] = 0;
    }
}

/* from..to into v (n of them, sorted, apart), one with those it touches:
   its place, or -1: a new one and no room */
static int span_add(struct span *v, int *n, int max, uint32_t from, uint32_t to)
{
    int i = 0, j;
    while (i < *n && seq_lt(v[i].to, from))
        i++;
    for (j = i; j < *n && seq_le(v[j].from, to); j++) {
        if (seq_lt(v[j].from, from))
            from = v[j].from;
        if (seq_lt(to, v[j].to))
            to = v[j].to;
    }
    if (i == j && *n == max)
        return -1;
    if (i == j)
        for (int m = (*n)++; m > i; m--)
            v[m] = v[m - 1];
    else if (j > i + 1) {
        for (int m = j; m < *n; m++)
            v[m - (j - i - 1)] = v[m];
        *n -= j - i - 1;
    }
    v[i].from = from;
    v[i].to = to;
    return i;
}

/* ---- the sender's side of SACK: what the peer has of what is past
   snd_una. The holes between: hole i ends where sacked[i] begins ---- */

/* hole i is lost, not late (RFC 6675's IsLost, DupThresh 3): three spans, or more than two segments, arrived after it */
static int hole_lost(const struct tcb *t, int i)
{
    uint32_t n = 0;
    if (t->nsacked - i >= 3)
        return 1;
    for (; i < t->nsacked; i++)
        n += t->sacked[i].to - t->sacked[i].from;
    return n > 2u * t->mss;
}

/* what is thought to be under way (its pipe): sent, not arrived, not lost; and what was sent again */
static uint32_t pipe_of(const struct tcb *t)
{
    uint32_t sum = 0, at = t->snd_una;
    for (int i = 0; i <= t->nsacked; i++) {
        uint32_t end = i < t->nsacked ? t->sacked[i].from : t->snd_max;
        if (i == t->nsacked || !hole_lost(t, i))
            sum += end - at;
        if (seq_lt(at, t->high_rxt))
            sum += (seq_lt(t->high_rxt, end) ? t->high_rxt : end) - at;
        if (i < t->nsacked)
            at = t->sacked[i].to;
    }
    return sum;
}

/* the next of the lost to send again: its length, or 0 */
static uint32_t next_lost(const struct tcb *t, uint32_t *seq)
{
    uint32_t at = t->snd_una;
    for (int i = 0; i < t->nsacked && hole_lost(t, i); i++) {
        uint32_t end = t->sacked[i].from;
        if (seq_lt(at, t->high_rxt))
            at = t->high_rxt;
        if (seq_lt(at, end)) {
            *seq = at;
            return end - at < t->mss ? end - at : t->mss;
        }
        at = t->sacked[i].to;
    }
    return 0;
}

/* of the bytes before seq, those the peer has */
static uint32_t sacked_before(const struct tcb *t, uint32_t seq)
{
    uint32_t n = 0;
    for (int i = 0; i < t->nsacked && seq_lt(t->sacked[i].from, seq); i++)
        n += (seq_lt(t->sacked[i].to, seq) ? t->sacked[i].to : seq) - t->sacked[i].from;
    return n;
}

/* snd_una moved on: what it passed (and a span at it: the peer has let
   that go again, which it may) is no longer in the list */
static void sacked_trim(struct tcb *t)
{
    int i = 0;
    while (i < t->nsacked && seq_le(t->sacked[i].from, t->snd_una))
        i++;
    for (int m = i; i && m < t->nsacked; m++)
        t->sacked[m - i] = t->sacked[m];
    t->nsacked -= i;
}

/* a segment's options: its SACK blocks into the list; how many bytes are
   new in it. Those not in what was sent past its ACK are passed over; a
   FIN is not kept in it. The first may be of what came twice (RFC 2883):
   up to its ACK, or in the second */
static uint32_t sack_rx(struct tcb *t, uint32_t ack, const uint8_t *opt, size_t len)
{
    if (!t->sack_ok || seq_lt(ack, t->snd_una) || seq_lt(t->snd_max, ack))
        return 0;
    uint32_t was = sacked_before(t, t->snd_max), end = t->snd_una + t->slen;
    if (seq_lt(t->snd_max, end))
        end = t->snd_max;
    for (size_t i = 0; i < len && opt[i];) {
        if (opt[i] == 1) {
            i++;
            continue;
        }
        if (i + 1 >= len || opt[i + 1] < 2 || i + opt[i + 1] > len)
            break;
        if (opt[i] == 5 && opt[i + 1] >= 10) {
            uint32_t v[4] = { 0 };
            memcpy(v, opt + i + 2, opt[i + 1] >= 18 ? 16 : 8);
            for (int k = 0; k < 4; k++)
                v[k] = ntohl(v[k]);
            if (seq_lt(v[0], v[1]) && (seq_le(v[1], ack) ||
                (opt[i + 1] >= 18 && seq_lt(ack, v[0]) && seq_le(v[2], v[0]) && seq_le(v[1], v[3])))) {
                t->dsacks++;
                if (t->undo && seq_le(t->undo_from, v[0]) && seq_le(v[1], t->snd_max))
                    t->undo_left -= v[1] - v[0];
            }
        }
        for (size_t k = i + 2; opt[i] == 5 && k + 8 <= i + opt[i + 1]; k += 8) {
            uint32_t v[2];
            memcpy(v, opt + k, 8);
            uint32_t from = ntohl(v[0]), to = ntohl(v[1]);
            if (!seq_lt(ack, from) || !seq_lt(from, to) || seq_lt(t->snd_max, to))
                continue;
            if (seq_lt(end, to))
                to = end;
            if (!seq_lt(from, to) || span_add(t->sacked, &t->nsacked, SACKED_MAX, from, to) >= 0)
                continue;
            struct span *last = &t->sacked[SACKED_MAX - 1];
            if (seq_lt(from, last->from)) {     /* (full: the first ones matter most) */
                t->nsacked--;
                span_add(t->sacked, &t->nsacked, SACKED_MAX, from, to);
            }
        }
        i += opt[i + 1];
    }
    uint32_t now = sacked_before(t, t->snd_max);
    return now > was ? now - was : 0;
}

/* the receiver's side: what is here past a gap, as an option (up to four
   blocks, the newest segment's first, as RFC 2018 wants it) at o; its length.
   Before them what came twice, so that the peer knows it sent that again
   for nothing (RFC 2883: Linux's then takes back its smaller window) */
static size_t sack_put(struct tcb *t, uint8_t *o)
{
    uint32_t said = 0;
    int n = 0;
    if (t->dup.from != t->dup.to) {
        uint32_t v[2] = { htonl(t->dup.from), htonl(t->dup.to) };
        memcpy(o + 4 + 8 * n++, v, 8);
        t->dup.from = t->dup.to;
    }
    for (int k = 0; k < 4 + t->nahead && n < 4; k++) {
        int i = k - 4;
        if (k < 4)
            for (i = 0; i < t->nahead && (seq_lt(t->late[k], t->ahead[i].from) || seq_le(t->ahead[i].to, t->late[k])); i++)
                ;
        if (i >= t->nahead || (said & 1u << i))
            continue;
        said |= 1u << i;
        uint32_t v[2] = { htonl(t->ahead[i].from), htonl(t->ahead[i].to) };
        memcpy(o + 4 + 8 * n++, v, 8);
    }
    if (!n)
        return 0;
    o[0] = o[1] = 1;
    o[2] = 5;
    o[3] = (uint8_t)(2 + 8 * n);
    return 4 + 8 * (size_t)n;
}

/* what output may send with inflight bytes past snd_una sent: the peer's window's room, and Reno's */
static uint32_t send_room(struct tcb *t, uint32_t inflight)
{
    if (!t->cwnd) {                     /* (from the first data on: RFC 6928's ten segments) */
        t->cwnd = 10u * t->mss;
        t->ssthresh = 0xFFFFFFFFu;
    }
    /* (Reno's counts what is under way: what the peer has past a gap is not) */
    uint32_t way = t->sack_ok && t->loss == LOSS_FAST ? pipe_of(t) : inflight - sacked_before(t, t->snd_nxt);
    uint32_t room = t->snd_wnd > inflight ? t->snd_wnd - inflight : 0, c = t->cwnd > way ? t->cwnd - way : 0;
    return room < c ? room : c;
}

/* a loss: half what is in flight, at least two segments (RFC 5681). What
   it was is kept, the first time of several in a row: undo */
static void cwnd_loss(struct tcb *t, int timeout)
{
    if (!t->loss) {
        t->undo = t->sack_ok ? UNDO_ARMED : 0;
        t->undo_from = t->snd_una;
        t->undo_cwnd = t->cwnd;
        t->undo_ssthresh = t->ssthresh;
        t->undo_left = t->tlp ? t->mss : 0;     /* (a probe under way: its second copy may be told of too) */
    }
    uint32_t flight = t->snd_max - t->snd_una, half = flight / 2;
    t->ssthresh = half > 2u * t->mss ? half : 2u * t->mss;
    t->cwnd = timeout ? t->mss : t->ssthresh;
}

/* the peer had all that went again since the loss: it was late, not lost
   (RFC 3708; Linux's tcp_try_undo_dsack). The window as it was before */
static void undo(struct tcb *t)
{
    if (t->loss || t->undo != UNDO_SENT || t->undo_left > 0)
        return;
    t->undo = 0;
    if (t->cwnd < t->undo_cwnd)
        t->cwnd = t->undo_cwnd;
    if (t->ssthresh < t->undo_ssthresh)
        t->ssthresh = t->undo_ssthresh;
}

#define IP_ROOM(t) ((t)->v6 ? 40u : 20u)        /* (before a segment: its IP header, ip_send_in and ip6_send_in) */
static int send_seg_now(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t off, size_t len, uint8_t *seg);

/* a segment out, with len bytes of the send ring from off; what it sends to ourselves is handled after its frame
   (and ip_send's, each with a packet's copy) is gone: a reply to it,
   sent from inside, nests one send less deep (the kernel stack: TCP
   over lo came near 16 KiB on ppc64le) */
static int send_seg(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t off, size_t len)
{
    /* (off the stack, as every packet on the way out: a segment, its IP
       packet and its frame at once were most of a kernel stack) */
    uint8_t *pkt = kmalloc(IP_ROOM(t) + sizeof(struct tcp_hdr) + 40 + len);
    if (!pkt)
        return -ENOMEM;
    net_loop_defer(1);
    uint8_t *was = net_tx_own;
    net_tx_own = pkt;                   /* (to ourselves: lo's queue keeps it, no copy) */
    int r = send_seg_now(t, seq, flags, off, len, pkt + IP_ROOM(t));
    if (net_tx_own == pkt)
        kfree(pkt);
    net_tx_own = was;
    net_loop_defer(0);
    return r;
}

/* a segment did not go out. A big one, to ourselves: perhaps for want of
   memory in one piece, or the address is no longer ours: smaller from here on */
static void not_sent(struct tcb *t)
{
    if (t->mss > MSS_OURS)
        t->mss = t->mss / 2 > MSS_OURS ? t->mss / 2 : MSS_OURS;
}

/* a segment that went out, counted; again: it was sent before */
static void sent(struct tcb *t, size_t n, int again)
{
    t->data_segs_out++;
    t->bytes_out += n;
    t->data_out_at = ticks;
    if (again) {
        t->resent++, t->bytes_resent += n;
        if (t->undo) {
            t->undo = UNDO_SENT;
            t->undo_left += (int64_t)n;
        }
    }
}

static __attribute__((noinline)) int send_seg_now(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t off,
                                                  size_t len, uint8_t *seg)
{
    struct tcp_hdr *h = (struct tcp_hdr *)seg;
    int ws = (flags & F_SYN) && t->ws_offer, sk = (flags & F_SYN) && t->sack_offer;
    size_t hl = sizeof *h + ((flags & F_SYN) ? 4 : 0) + (sk ? 4 : 0) + (ws ? 4 : 0);
    if ((t->nahead || t->dup.from != t->dup.to) && t->sack_ok && !len && !(flags & (F_SYN | F_RST | F_FIN)))
        hl += sack_put(t, seg + sizeof *h);     /* (data goes without: each segment past a gap is answered by itself) */
    t->segs_out++;
    h->sport = htons(t->lport);
    h->dport = htons(t->rport);
    h->seq = htonl(seq);
    h->ack = htonl((flags & F_ACK) ? t->rcv_nxt : 0);
    h->off = (uint8_t)((hl / 4) << 4);
    h->flags = flags;
    /* the window: a SYN's never scaled (RFC 7323), any other's >> rcv_wscale */
    uint32_t w = rbuf_free(t), shift = (flags & F_SYN) ? 0 : t->rcv_wscale;
    if ((w >> shift) > MAX_WINDOW)
        w = (uint32_t)MAX_WINDOW << shift;
    t->adv_wnd = w >> shift << shift;
    h->wnd = htons((uint16_t)(w >> shift));
    h->sum = 0;
    h->urg = 0;
    if (flags & F_ACK) {
        t->acked_to = t->rcv_nxt;
        t->ack_at = 0;
    }
    net_tx_opt = (struct net_tx_opt){ t->ttl, t->tos, t->oif };
    net_tx_mark = t->sock ? t->sock->mark : 0;
    net_fl = (struct net_flow){ .uid = t->uid };
    uint8_t lip4[4] = { (uint8_t)(t->lip >> 24), (uint8_t)(t->lip >> 16), (uint8_t)(t->lip >> 8), (uint8_t)t->lip };
    net_flow_of(t->v6 ? t->lip6 : lip4, t->v6, IPPROTO_TCP, t->tos, seg, sizeof *h);
    if (flags & F_SYN) {                /* MSS option */
        seg[sizeof *h] = 2;
        seg[sizeof *h + 1] = 4;
        uint16_t ours = t->v6 ? mss_to6(t->rip6, t->scope) : mss_to(t->rip);
        if (net_route_advmss && ours > net_route_advmss)
            ours = (uint16_t)net_route_advmss;
        if (t->maxseg && ours > t->maxseg)
            ours = (uint16_t)t->maxseg;
        seg[sizeof *h + 2] = (uint8_t)(ours >> 8);
        seg[sizeof *h + 3] = (uint8_t)ours;
        uint8_t *o = seg + sizeof *h + 4;
        if (sk) {                       /* NOP, NOP, SACK permitted */
            o[0] = o[1] = 1;
            o[2] = 4;
            o[3] = 2;
            o += 4;
        }
        if (ws) {                       /* NOP, window scale */
            o[0] = 1;
            o[1] = 3;
            o[2] = 3;
            o[3] = RCV_WSCALE;
        }
    }
    if (len)
        sbuf_get(t, off, seg + hl, (uint32_t)len);
    if (t->v6) {
        uint8_t src6[16];
        if (!in6_is_any(t->lip6))
            memcpy(src6, t->lip6, 16);
        else if (!ip6_src_for(t->rip6, t->scope, src6)) {
            net_tx_opt = (struct net_tx_opt){ 0 };
            net_tx_mark = 0;
            net_fl = (struct net_flow){ 0 };
            return -ENETUNREACH;
        }
        h->sum = inet_checksum(seg, hl + len, pseudo6_sum(src6, t->rip6, IPPROTO_TCP, (uint32_t)(hl + len)));
        net_tx_cg = t->cg;
        int r6 = ip6_send_in(src6, t->rip6, t->scope ? t->scope : t->oif, IPPROTO_TCP, 0, seg, hl + len);
        net_tx_opt = (struct net_tx_opt){ 0 };
        net_tx_mark = 0;
        net_tx_cg = 0;
        return r6 == IP_FILTERED ? -1 : r6;
    }
    uint32_t src = t->lip ? t->lip : net_src_for(t->rip);
    h->sum = inet_checksum(seg, hl + len, pseudo_sum(src, t->rip, IPPROTO_TCP, (uint16_t)(hl + len)));
    net_tx_cg = t->cg;
    int r = ip_send_in(src, t->rip, IPPROTO_TCP, seg, hl + len);
    net_tx_opt = (struct net_tx_opt){ 0 };
    net_tx_mark = 0;
    net_tx_cg = 0;
    return r;
}

/* RSTs for segments nothing here has (to other hosts: 200 a second at most) */
static struct net_rate rst_rate;

static void from_rx6(struct tcb *c)
{
    if (!rx6.on)
        return;
    c->v6 = 1;
    memcpy(c->lip6, rx6.dst, 16);
    memcpy(c->rip6, rx6.src, 16);
    c->scope = in6_is_ll(rx6.src) ? rx6.iif : 0;
}

static void send_rst_for(uint32_t src, uint32_t dst, const struct tcp_hdr *in, size_t datalen)
{
    if (!(rx6.on ? ip6_is_ours(rx6.src) : net_is_ours(src)) && !net_rate_ok(&rst_rate, 200, 50))
        return;
    struct tcb tmp;
    memset(&tmp, 0, sizeof tmp);
    from_rx6(&tmp);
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
    send_seg(&tmp, seq, flags, 0, 0);
}

static void arm(struct tcb *t)
{
    if (!t->rto_at)
        t->rto_at = ticks + t->rto;
    if (t->user_timeout && t->rto_at > t->stuck_since + t->user_timeout && ticks < t->stuck_since + t->user_timeout)
        t->rto_at = t->stuck_since + t->user_timeout;   /* (TCP_USER_TIMEOUT: looked at in time) */
}

/* the options of its socket's a connection heeds, from the socket */
static void opts_from(struct tcb *t, const struct socket *s)
{
    t->ttl = (uint8_t)(t->v6 ? s->hlim6 : s->o.ttl);
    t->tos = (uint8_t)(t->v6 ? s->o.tclass6 : s->o.tos);
    t->oif = s->o.bindif == 1 /* lo */ ? 0 : s->o.bindif;
    t->maxseg = s->o.maxseg;
    t->uid = s->uid;
    t->sock6 = s->v6;
    if (t->maxseg && t->mss > t->maxseg)
        t->mss = (uint16_t)t->maxseg;
    t->syncnt = s->o.syncnt;
    t->user_timeout = s->o.user_timeout ? (uint32_t)(((uint64_t)s->o.user_timeout * HZ + 999) / 1000) : 0;
}

void tcp_opts_changed(struct socket *s)
{
    if (s->tcb)
        opts_from(s->tcb, s);
}

int tcp_mss_now(struct socket *s, int otherwise)
{
    return s->tcb && s->tcb->state != LISTEN && s->tcb->state != CLOSED ? s->tcb->mss : otherwise;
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

/* the buffers, once a connection is (about to be) established; 0 or -1 */
static int tcb_bufs(struct tcb *t)
{
    if (!t->sbuf)
        t->sbuf = kmalloc(t->scap = RING_MIN);
    if (!t->rbuf)
        t->rbuf = kmalloc(t->rcap = RING_MIN);
    return t->sbuf && t->rbuf ? 0 : -1;
}

/* bufs: with its buffers (a half-open one has none) */
static struct tcb *tcb_new(int bufs, struct cgroup *cg)
{
    struct tcb *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    if (bufs && tcb_bufs(t) < 0) {
        kfree(t->sbuf);
        kfree(t->rbuf);
        kfree(t);
        return 0;
    }
    t->rto = t->rto_base = RTO_INIT;
    t->mss = MSS_DEFAULT;
    t->quick = QUICK;
    t->data_out_at = t->data_in_at = t->ack_in_at = ticks;
    t->net = net_now();
    net_hold(t->net);
    t->cg = cgroup_hold(cg);
    t->next = tcbs;
    tcbs = t;
    return t;
}

/* RFC 6528: the initial sequence number is a keyed hash of the address
   pair plus a clock that ticks every 4 microseconds; one connection's
   tells nothing of another's (the old one, an LCG plus ticks, did: a
   connection could be spoofed from any address; the audit's H2) */
static uint32_t isn_for(uint32_t lip, uint16_t lport, uint32_t rip, uint16_t rport)
{
    uint64_t h = net_hash((uint64_t)lip << 32 | rip, (uint64_t)lport << 16 | rport, 0x15);
    return (uint32_t)h + (uint32_t)(clock_ns() >> 12);
}

static void set_iss(struct tcb *t)
{
    t->iss = isn_for(t->lip, t->lport, t->rip, t->rport);
    t->syn_ns = clock_ns();
    t->snd_una = t->iss;
    t->snd_nxt = t->snd_max = t->iss + 1;       /* (the SYN; set before sending: on loopback the reply is immediate) */
}

/* SYN cookies: past the listener's backlog of half-open connections, the
   SYN-ACK's sequence number carries the connection instead of a tcb. It
   is a keyed hash of the address pair, the peer's sequence number and a
   counter of 64-second steps, its low 3 bits the MSS (an index into
   cookie_mss); the handshake's last ACK brings it back. */
static const uint16_t cookie_mss[4] = { 536, 1200, 1440, 1460 };

static uint32_t cookie_make(uint32_t lip, uint16_t lport, uint32_t rip, uint16_t rport, uint32_t pisn,
                            uint64_t count, int mi)
{
    uint64_t h = net_hash((uint64_t)lip << 32 | rip, (uint64_t)pisn << 32 | (uint32_t)lport << 16 | rport,
                          count << 8 | 0xc0);
    return ((uint32_t)h & ~7u) | (uint32_t)mi;
}

static uint64_t cookie_count(void)
{
    return clock_ns() >> 36;
}

/* the MSS index a cookie for this ACK carries, or -1: not ours (this
   step's or the last one's) */
static int cookie_check(uint32_t lip, uint16_t lport, uint32_t rip, uint16_t rport, uint32_t seq, uint32_t ack)
{
    uint32_t c = ack - 1;
    int mi = (int)(c & 7);
    if (mi > 3)
        return -1;
    uint64_t now = cookie_count();
    for (uint64_t k = 0; k < 2; k++)
        if (cookie_make(lip, lport, rip, rport, seq - 1, now - k, mi) == c)
            return mi;
    return -1;
}

/* a half-open connection leaves its listener's count (established, or
   gone: then it leaves the listener too) */
static void half_open_uncount(struct tcb *t)
{
    if (t->listener && t->listener->tcb && t->listener->tcb->nsyn > 0)
        t->listener->tcb->nsyn--;
}

static void half_open_gone(struct tcb *t)
{
    half_open_uncount(t);
    t->listener = 0;
}

/* simultaneous open (RFC 9293 3.5): our connect's SYN crossed the peer's.
   SYN_RCVD, but with a socket and no listener */
static int crossed(const struct tcb *t)
{
    return t->state == SYN_RCVD && t->sock;
}

static int connecting(const struct tcb *t)
{
    return t->state == SYN_SENT || crossed(t);
}

/* A connection its program closed: nothing is read from it any more (data
   that comes is answered with a RST, or only acknowledged), and with all
   it sent acknowledged nothing is sent again either: its buffers go. In
   TIME_WAIT they held 2 buffers a connection for its two seconds: some
   2000 closes filled 1 GiB and SYNs went unanswered. */
static void orphan_slim(struct tcb *t)
{
    if (t->sock || t->listener)
        return;
    kfree(t->rbuf);
    t->rbuf = 0;
    if (!t->slen) {
        kfree(t->sbuf);
        t->sbuf = 0;
    }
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
    for (int i = 0; i < RING_GROWS; i++)
        kfree(t->rold[i]);
    if (!t->loose)
        net_put(t->net);
    cgroup_put(t->cg);
    kfree(t);
}

/* a namespace gone: the connections that did not hold it */
void tcp_ns_gone(struct ns *n)
{
    for (struct tcb *t = tcbs, *next; t; t = next) {
        next = t->next;
        if (t->net == n)
            tcb_free(t);
    }
}

/* gone to CLOSED: free it if nobody holds it */
#define MIN_ORPHANS 256
#define ORPHAN_TIME (120 * HZ)

/* no room for one more closed connection that still has data to send: a
   peer that never opens its window keeps its buffer, up to ORPHAN_TIME.
   Past MIN_ORPHANS of them, one for each 256 KiB of memory and an eighth of
   it in buffers (as Linux's tcp_max_orphans goes by memory; 256 on any
   machine, and a busy server's last answers were thrown away). One in
   TIME_WAIT, or waiting for the peer's FIN with all its data acked, holds
   nothing, and is not counted */
static int orphans_full(void)
{
    uint64_t n = 0, held = 0, pages = frames_total();
    for (struct tcb *c = tcbs; c; c = c->next)
        if (!c->sock && !c->listener && c->state != CLOSED && c->state != TIME_WAIT && c->slen > 0)
            n++, held += c->scap;
    return n >= MIN_ORPHANS && (n >= pages / 64 || held >= pages * 4096 / 8);
}

static void to_closed(struct tcb *t)
{
    t->state = CLOSED;
    t->rto_at = 0;
    t->ack_at = 0;
    wake(t);
    if (!t->sock && !t->listener)
        tcb_free(t);
}

/* n bytes at seq again, no further than what was sent; 0: nothing sent */
static uint32_t resend(struct tcb *t, uint32_t seq, uint32_t n)
{
    uint32_t off = seq - t->snd_una, most = t->snd_max - t->snd_una < t->slen ? t->snd_max - t->snd_una : t->slen;
    if (off >= most)
        return 0;
    if (n > most - off)
        n = most - off;
    t->rtt_on = 0;                      /* (Karn: no sample from a resent segment) */
    int fin = t->fin_sent && off + n == t->slen;        /* (the FIN sent after it again too) */
    int r = send_seg(t, seq, (uint8_t)(F_ACK | F_PSH | (fin ? F_FIN : 0)), off, n);
    if (r < 0 && r != IP_FILTERED) {
        not_sent(t);
        return 0;
    }
    sent(t, n, 1);
    return n;
}

/* the segment at snd_una was lost: it alone again (the peer keeps what
   came after it: its next ACK jumps ahead). 0: there is none */
static int resend_first(struct tcb *t)
{
    uint32_t inflight = t->snd_nxt - t->snd_una;
    uint32_t n = inflight < t->slen ? inflight : t->slen;
    if (n > t->mss)
        n = t->mss;
    if (t->nsacked && n > t->sacked[0].from - t->snd_una)
        n = t->sacked[0].from - t->snd_una;
    if (!n)
        return 0;
    if (!resend(t, t->snd_una, n))
        t->out_blocked = 1;
    else if (seq_lt(t->high_rxt, t->snd_una + n))
        t->high_rxt = t->snd_una + n;
    t->rxt_mark = t->snd_max;
    t->rto_at = ticks + t->rto;
    return 1;
}

/* a loss: made good (RFC 6675), the rest by output */
static void recover(struct tcb *t)
{
    t->recover = t->snd_max;
    cwnd_loss(t, 0);
    t->high_rxt = t->snd_una;
    t->tlp = 0;
    if (resend_first(t))
        t->loss = LOSS_FAST;
}

/* Send what the window allows, then a FIN if one is wanted. */
static void output(struct tcb *t)
{
    int fast = t->sack_ok && t->loss == LOSS_FAST;
    int left = fast ? 3 : 0x7FFFFFFF;   /* (much lost at once leaves much room: not all of it in one burst) */
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT && t->state != FIN_WAIT_1 &&
        t->state != CLOSING && t->state != LAST_ACK)
        return;
    while (fast && left) {              /* what was lost first */
        uint32_t seq, n = next_lost(t, &seq);
        if (!n || pipe_of(t) + n > t->cwnd)
            break;
        if (!(n = resend(t, seq, n))) {
            t->out_blocked = 1;
            break;
        }
        t->high_rxt = seq + n;
        arm(t);
        left--;
    }
    for (; left; left--) {
        /* (after a timeout: not what the peer has) */
        for (int i = 0; i < t->nsacked && seq_le(t->sacked[i].from, t->snd_nxt); i++)
            if (seq_lt(t->snd_nxt, t->sacked[i].to))
                t->snd_nxt = t->sacked[i].to;
        uint32_t inflight = t->snd_nxt - t->snd_una;
        if (t->fin_sent)
            break;
        if (inflight > t->slen)
            break;
        uint32_t unsent = t->slen - inflight;
        if (!unsent)
            break;
        uint32_t room = send_room(t, inflight);
        uint32_t n = unsent < room ? unsent : room;
        if (n > t->mss)
            n = t->mss;
        if (!n)
            break;
        if (n < t->mss && n < unsent && inflight)
            break;                      /* the window's fault, not the data's: wait for more of it */
        for (int i = 0; i < t->nsacked; i++)
            if (seq_lt(t->snd_nxt, t->sacked[i].from)) {
                if (n > t->sacked[i].from - t->snd_nxt)
                    n = t->sacked[i].from - t->snd_nxt;
                break;
            }
        uint32_t seq = t->snd_nxt, max_was = t->snd_max;
        t->snd_nxt += n;
        if (seq_lt(t->snd_max, t->snd_nxt))
            t->snd_max = t->snd_nxt;
        arm(t);
        /* new data: time it. Set before it goes: to ourselves its ACK comes
           back inside send_seg (set after, the next write's ACK ended it,
           however much later: the program's pauses were in the round trip) */
        int timed = !t->rtt_on && !fast && seq_le(max_was, seq);     /* (in a recovery its ACK waits for the gap) */
        if (timed) {
            t->rtt_on = 1;
            t->rtt_seq = seq + n;
            t->rtt_at = ticks;
            t->rtt_ns = clock_ns();
        }
        int r = send_seg(t, seq, F_ACK | F_PSH, inflight, n);
        if (r < 0 && r != IP_FILTERED) {        /* (the card's ring full): not sent; again next tick */
            if (timed)
                t->rtt_on = 0;
            t->snd_nxt = seq;
            t->snd_max = max_was;
            t->out_blocked = 1;
            not_sent(t);
            break;
        }
        sent(t, n, seq_lt(seq, max_was));
    }
    if (t->fin_wanted && !t->fin_sent && t->snd_nxt - t->snd_una == t->slen) {
        uint32_t seq = t->snd_nxt;
        if (!t->slen && seq == t->snd_max)
            t->stuck_since = ticks;
        t->snd_nxt++;
        if (seq_lt(t->snd_max, t->snd_nxt))
            t->snd_max = t->snd_nxt;
        t->fin_sent = 1;
        if (t->state == ESTABLISHED)
            t->state = FIN_WAIT_1;
        else if (t->state == CLOSE_WAIT)
            t->state = LAST_ACK;
        arm(t);
        send_seg(t, seq, F_FIN | F_ACK, 0, 0);
    }
}

/* an ICMP error about a segment of ours (ticket 0093), as Linux's tcp_v4_err: a connection being made fails
   at once on a hard one (port or protocol unreachable...); otherwise kept, told if the retries run out */
void tcp_icmp_err(uint32_t lip, uint16_t lport, uint32_t rip, uint16_t rport, int err, int fatal)
{
    for (struct tcb *t = tcbs; t; t = t->next) {
        if (t->state == LISTEN || t->v6 || t->lport != lport || t->rip != rip || t->rport != rport ||
            (t->lip && t->lip != lip) || t->net != net_now())
            continue;
        if (fatal && (t->state == SYN_SENT || t->state == SYN_RCVD)) {
            t->err = err;
            if (t->state == SYN_RCVD)
                half_open_gone(t);
            to_closed(t);
        } else {
            t->soft_err = err;
        }
        return;
    }
}

/* an ICMPv6 error about one of our IPv6 segments (lip6:lport to rip6:rport);
   err EMSGSIZE: a Packet Too Big, the path's MTU now pmtu: smaller segments,
   what was sent sent again at once */
void tcp_icmp_err6(const uint8_t *lip6, uint16_t lport, const uint8_t *rip6, uint16_t rport, int err, int fatal,
                   uint32_t pmtu)
{
    for (struct tcb *t = tcbs; t; t = t->next) {
        if (t->state == LISTEN || !t->v6 || t->lport != lport || t->rport != rport || !in6_eq(t->rip6, rip6) ||
            (!in6_is_any(t->lip6) && !in6_eq(t->lip6, lip6)) || t->net != net_now())
            continue;
        if (err == EMSGSIZE) {
            uint32_t m = (pmtu < 1280 ? 1280 : pmtu) - 60;
            if (m < t->mss) {
                t->mss = (uint16_t)m;
                t->snd_nxt = t->snd_una;        /* (go back: what was too big goes again, smaller) */
                output(t);
            }
            return;
        }
        if (fatal && (t->state == SYN_SENT || t->state == SYN_RCVD)) {
            t->err = err;
            if (t->state == SYN_RCVD)
                half_open_gone(t);
            to_closed(t);
        } else {
            t->soft_err = err;
        }
        return;
    }
}

/* listener t against the best so far: bound to the address, to the
   interface, before others; of SO_REUSEPORT's equals one by the peer
   (always the same: the cookies' last ACK finds it again) */
struct pick { struct tcb *best; int score; uint32_t same, hash; };

static void pick_listener(struct pick *p, struct tcb *t, int exact)
{
    int score = exact * 2 + (t->sock && t->sock->o.bindif);
    if (!p->best || score > p->score) {
        p->best = t, p->score = score, p->same = 1;
    } else if (score == p->score && t->sock && p->best->sock && sock_shares(t->sock, p->best->sock)) {
        p->same++;
        if ((p->hash * (p->same * 2 + 1) >> 8) % p->same == 0)
            p->best = t;
    }
}

static struct tcb *find(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    struct pick p = { 0, 0, 0, (src ^ (uint32_t)sport << 16 ^ sport) * 0x9E3779B1u };
    p.hash ^= p.hash >> 15;
    int in = net_rx_pkt.iif;
#define IF_OK(t) (!(t)->sock || !(t)->sock->o.bindif || (t)->sock->o.bindif == in)
    if (rx6.on) {                       /* IPv6: by the whole addresses */
        for (struct tcb *t = tcbs; t; t = t->next) {
            if (t->lport != dport || t->net != net_now() || !IF_OK(t))
                continue;
            if (t->state == LISTEN) {
                if (!(t->acc & ACC6))
                    continue;
                if (in6_eq(t->lip6, rx6.dst) || in6_is_any(t->lip6))
                    pick_listener(&p, t, !in6_is_any(t->lip6));
                continue;
            }
            if (t->v6 && in6_eq(t->rip6, rx6.src) && t->rport == sport &&
                (in6_is_any(t->lip6) || in6_eq(t->lip6, rx6.dst)))
                return t;
        }
        return p.best;
    }
    for (struct tcb *t = tcbs; t; t = t->next) {
        if (t->lport != dport || t->net != net_now() || t->v6 || !IF_OK(t) || (t->state == LISTEN && !(t->acc & ACC4)))
            continue;
        if (t->state == LISTEN) {
            if (t->lip == dst || !t->lip)
                pick_listener(&p, t, t->lip != 0);
            continue;
        }
        /* (a CLOSED one waits only for its socket to let it go: a new
           connection on the same ports is the listener's, as Linux's
           closed sockets are out of its hash; found, its SYN was refused) */
        if (t->rip == src && t->rport == sport && (!t->lip || t->lip == dst) && t->state != CLOSED)
            return t;
    }
    return p.best;
}

/* a SYN's options: the MSS into t, and sack_ok; the window scale it offers, or -1 */
static int parse_mss(struct tcb *t, const uint8_t *opt, size_t len)
{
    size_t i = 0;
    int ws = -1;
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
            /* (0 stalled the connection: output sent nothing, for ever) */
            uint16_t most = t->v6 ? mss_to6(t->rip6, t->scope) : mss_to(t->rip);
            t->mss = m < MSS_MIN ? MSS_MIN : m < most ? m : most;
            if (t->maxseg && t->mss > t->maxseg)
                t->mss = (uint16_t)t->maxseg;
        }
        if (kind == 3 && opt[i + 1] == 3 && i + 2 < len)
            ws = opt[i + 2] > 14 ? 14 : opt[i + 2];     /* (RFC 7323: 14 at most) */
        if (kind == 4 && opt[i + 1] == 2)
            t->sack_ok = 1;             /* (the peer's half: the caller asks for ours) */
        i += opt[i + 1];
    }
    return ws;
}

/* the handshake's scale options: both sent one, or neither end scales */
static void set_wscale(struct tcb *t, int peer)
{
    if (peer < 0 || !t->ws_offer) {
        t->snd_wscale = t->rcv_wscale = 0;
        return;
    }
    t->snd_wscale = (uint8_t)peer;
    t->rcv_wscale = RCV_WSCALE;
}

/* a round trip measured (ticks): RFC 6298's smoothed estimate, the timer
   from it (Jacobson's scaled arithmetic) */
static void rtt_sample(struct tcb *t, uint32_t m)
{
    if (!m)
        m = 1;                          /* (a tick's resolution) */
    if (!t->srtt8) {
        t->srtt8 = m << 3;
        t->rttvar4 = m << 1;
    } else {
        int32_t err = (int32_t)m - (int32_t)(t->srtt8 >> 3);
        t->srtt8 += (uint32_t)err;
        if (err < 0)
            err = -err;
        t->rttvar4 += (uint32_t)(err - (int32_t)(t->rttvar4 >> 2));
    }
    uint32_t rto = (t->srtt8 >> 3) + t->rttvar4;
    t->rto_base = rto < RTO_MIN ? RTO_MIN : rto > RTO_MAX ? RTO_MAX : rto;
}

/* the same in microseconds since a clock_ns, for TCP_INFO (the timer's ticks are 10 ms) */
static void rtt_us_sample(struct tcb *t, uint64_t since)
{
    uint64_t d = (clock_ns() - since) / 1000;
    uint32_t us = d < 1 ? 1 : d > 100000000 ? 100000000 : (uint32_t)d;
    if (!t->min_rtt_us || us < t->min_rtt_us)
        t->min_rtt_us = us;
    if (!t->srtt_us) {
        t->srtt_us = us;
        t->rttvar_us = us / 2;
        return;
    }
    int32_t e = (int32_t)us - (int32_t)t->srtt_us, a = e < 0 ? -e : e;
    t->srtt_us = (uint32_t)((int32_t)t->srtt_us + e / 8);
    t->rttvar_us = (uint32_t)((int32_t)t->rttvar_us + (a - (int32_t)t->rttvar_us) / 4);
}

/* the handshake's round trip, unless a SYN went twice: the first timer
   is from it (one second without) */
static void rtt_handshake(struct tcb *t)
{
    if (t->retries)
        return;
    rtt_us_sample(t, t->syn_ns);
    rtt_sample(t, t->srtt_us / (1000000 / HZ));
    t->rto = t->rto_base;
}

/* a segment's ACK where the connection is up: 0, one to drop (RFC 5961's
   check: of nothing we sent, or older than any window could have been) */
static int ack_ok(struct tcb *t, uint32_t ack)
{
    return !seq_lt(t->snd_max, ack) && !seq_lt(ack, t->snd_una - ((uint32_t)MAX_WINDOW << t->snd_wscale));
}

/* [from, to) came again */
static void came_twice(struct tcb *t, uint32_t from, uint32_t to)
{
    if (t->sack_ok && net_nif()->tcp_dsack && seq_lt(from, to))
        t->dup = (struct span){ from, to };
}

/* Data past a gap, seq not rcv_nxt: kept at its place in rbuf (which the
   window offered: none of it is another's), given with what fills the
   gap. 0: not in the window, or not one to keep (its FIN is not: the
   peer sends that again) */
static int keep_ahead(struct tcb *t, uint32_t seq, uint32_t ack, const uint8_t *data, size_t dlen)
{
    uint32_t off = seq - t->rcv_nxt, room = rbuf_free(t);
    if (!dlen || off >= room || !t->rbuf || (!t->sock && !t->listener) || t->closing || !ack_ok(t, ack) ||
        (t->state != ESTABLISHED && t->state != FIN_WAIT_1 && t->state != FIN_WAIT_2))
        return 0;
    uint32_t n = room - off < dlen ? room - off : (uint32_t)dlen;
    if (!rbuf_room(t, t->rlen + off + n))
        return 1;
    for (int i = 0; i < t->nahead; i++) /* (what of it is here already: the first such part) */
        if (seq_lt(seq, t->ahead[i].to) && seq_lt(t->ahead[i].from, seq + n)) {
            came_twice(t, seq_lt(seq, t->ahead[i].from) ? t->ahead[i].from : seq,
                       seq_lt(seq + n, t->ahead[i].to) ? seq + n : t->ahead[i].to);
            break;
        }
    if (span_add(t->ahead, &t->nahead, AHEAD_MAX, seq, seq + n) < 0)
        return 1;                       /* (too many gaps: dropped, and told where we are) */
    ring_put(t->rbuf, t->rcap, t->rhead + t->rlen + off, data, n);
    for (int m = 3; m > 0; m--)
        t->late[m] = t->late[m - 1];
    t->late[0] = seq;
    return 1;
}

/* a FIN past a gap, after dlen bytes at seq that were all kept: noted,
   its turn comes (before, it was dropped, and the peer's timer sent it
   again) */
static int fin_past_gap(struct tcb *t, uint32_t seq, uint32_t ack, size_t dlen)
{
    uint32_t at = seq + (uint32_t)dlen;
    if (at - t->rcv_nxt > rbuf_free(t) || !ack_ok(t, ack) ||
        (t->state != ESTABLISHED && t->state != FIN_WAIT_1 && t->state != FIN_WAIT_2))
        return 0;
    if (dlen) {
        int i = 0;
        while (i < t->nahead && t->ahead[i].to != at)
            i++;
        if (i == t->nahead)
            return 0;
    }
    t->fin_ahead = 1;
    t->fin_at = at;
    return 1;
}

/* rcv_nxt moved on: what was kept and now follows it is received */
static void take_ahead(struct tcb *t)
{
    int i = 0;
    for (; i < t->nahead && seq_le(t->ahead[i].from, t->rcv_nxt); i++)
        if (seq_lt(t->rcv_nxt, t->ahead[i].to)) {
            uint32_t n = t->ahead[i].to - t->rcv_nxt;
            t->rlen += n;
            t->rcv_nxt += n;
            t->bytes_in += n;
        }
    for (int m = i; i && m < t->nahead; m++)
        t->ahead[m - i] = t->ahead[m];
    t->nahead -= i;
}

/* our sent data acknowledged up to ack; pure: the segment had no data,
   SYN or FIN (a duplicate ACK if it acknowledges nothing new); news:
   the bytes its SACK blocks told of for the first time (with SACK that,
   whatever else the segment is, makes it a duplicate ACK) */
static void take_ack(struct tcb *t, uint32_t ack, uint32_t wnd, int pure, uint32_t news)
{
    if (news || (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_max))) {
        t->moved_at = ticks;
        t->probed = 0;
    }
    if (t->tlp && seq_lt(t->tlp_end, ack) && seq_le(ack, t->snd_max)) {
        /* on past the probe, and no second ACK of it: the first had been
           lost, and nobody else has told (as Linux's tcp_process_tlp_ack) */
        t->tlp = 0;
        t->undo = 0;                    /* (a loss of its own: an older one's window is not to come back) */
        if (!t->loss)
            t->cwnd = t->ssthresh = t->cwnd / 2 > 2u * t->mss ? t->cwnd / 2 : 2u * t->mss;
    } else if (t->tlp && pure && !news && ack == t->snd_una && ack == t->tlp_end) {
        t->tlp = 0;                     /* (both arrived: nothing lost) */
    }
    if (t->sack_ok) {
        if (news && ack == t->snd_una)
            t->dupacks++;
    } else if (pure && ack == t->snd_una && t->snd_nxt != t->snd_una && wnd == t->snd_wnd) {
        t->dupacks++;
        if (t->loss == LOSS_FAST) {
            t->cwnd += t->mss;          /* (one more has left the network: room for a new one) */
        } else if (t->dupacks == 3 && !t->loss) {       /* (after a timeout they may be answers to what was sent twice) */
            t->recover = t->snd_max;
            cwnd_loss(t, 0);
            if (resend_first(t)) {
                t->loss = LOSS_FAST;
                t->cwnd += 3u * t->mss;
            }
        }
    }
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_max)) {
        uint32_t acked = ack - t->snd_una;
        int next_gap = 0;
        if (seq_lt(t->snd_nxt, ack)) {
            /* past what went again since a timeout: the peer had kept the
               rest (ignored, it was sent again and again until the
               connection was given up) */
            if (acked > t->slen && t->fin_wanted && !t->fin_sent) {     /* (the FIN too) */
                t->fin_sent = 1;
                if (t->state == ESTABLISHED)
                    t->state = FIN_WAIT_1;
                else if (t->state == CLOSE_WAIT)
                    t->state = LAST_ACK;
            }
            t->snd_nxt = ack;
        }
        uint32_t data = acked;
        if (t->fin_sent && ack == t->snd_nxt)
            data--;                     /* the FIN takes a sequence number */
        if (data > t->slen)
            data = t->slen;
        if (data) {
            t->shead = (t->shead + data) & (t->scap - 1);
            t->slen -= data;
            t->bytes_acked += data;
        }
        if (t->loss == LOSS_FAST) {
            if (seq_le(t->recover, ack)) {
                t->loss = 0;
                t->cwnd = t->ssthresh;
            } else {                    /* up to the next one lost: that one now, not at the timeout */
                next_gap = !t->sack_ok || seq_le(t->high_rxt, ack);     /* (SACK: unless it went already) */
                if (!t->sack_ok)
                    t->cwnd = (t->cwnd > acked ? t->cwnd - acked : 0) + t->mss;
                t->rxt_mark = t->snd_max;
            }
        } else if (t->cwnd) {           /* Reno: slow start, then a segment a round trip */
            /* (by the bytes, not the ACKs: one of two segments counts for
               both, RFC 3465; more only as two, and after a timeout as one) */
            uint32_t most = t->loss == LOSS_TIMEOUT ? t->mss : 2u * t->mss, by = acked < most ? acked : most;
            if (t->cwnd < t->ssthresh)
                t->cwnd += by;
            else
                t->cwnd += t->mss * by / t->cwnd ? t->mss * by / t->cwnd : 1;
            if (t->cwnd > 4u * SBUF)
                t->cwnd = 4u * SBUF;
        }
        if (t->loss == LOSS_TIMEOUT && seq_le(t->recover, ack))
            t->loss = 0;
        t->snd_una = ack;
        sacked_trim(t);
        t->stuck_since = ticks;
        t->retries = 0, t->soft_err = 0;
        t->dupacks = 0;
        if (t->rtt_on && seq_le(t->rtt_seq, ack)) {
            rtt_sample(t, (uint32_t)(ticks - t->rtt_at));
            rtt_us_sample(t, t->rtt_ns);
            t->rtt_on = 0;
        }
        t->rto = t->rto_base;
        t->rto_at = t->snd_una == t->snd_nxt ? 0 : ticks + t->rto;
        if (next_gap)
            resend_first(t);
        wake(t);
    }
    if (seq_le(t->snd_una, ack))
        t->snd_wnd = wnd;
    undo(t);
    if (!t->nsacked)
        return;
    if (!t->loss && (t->dupacks >= 3 || hole_lost(t, 0)))
        recover(t);
    if (t->loss == LOSS_FAST && seq_lt(t->rxt_mark + 2u * t->mss, t->sacked[t->nsacked - 1].to))
        resend_first(t);                /* what was sent after it arrived: it was lost again */
}

/* established: onto its listener's accept queue (there is one: callers
   check) */
static void enqueue_accept(struct tcb *t)
{
    struct socket *l = t->listener;
    struct tcb **pp = &l->acceptq;
    while (*pp)
        pp = &(*pp)->qnext;
    *pp = t;
    t->qnext = 0;
    l->nq++;
    wake(t);
}

/* the SYN-ACK for a cookie: nothing kept */

static void send_cookie(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq,
                        const uint8_t *opt, size_t optlen)
{
    struct tcb tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.mss = 0;
    parse_mss(&tmp, opt, optlen);
    int mi = 0;
    for (int i = 3; i > 0; i--)
        if (tmp.mss >= cookie_mss[i]) {
            mi = i;
            break;
        }
    tmp.lip = dst;
    tmp.rip = src;
    from_rx6(&tmp);
    tmp.lport = dport;
    tmp.rport = sport;
    tmp.rcv_nxt = seq + 1;
    send_seg(&tmp, cookie_make(dst, dport, src, sport, seq, cookie_count(), mi), F_SYN | F_ACK, 0, 0);
}

/* data taken in order: is its ACK due at once? Not the odd full segment of
   a stream that runs: the next one's tells of both, or the timer (DELACK).
   At once: a segment that is not full (the end of what was sent), two, a
   connection new, idle until now or just out of a gap, and where little of
   the window is left */
static int ack_now(struct tcb *t, size_t dlen)
{
    uint32_t held = t->rcv_nxt - t->acked_to;
    if (t->quick > 0) {
        t->quick--;
        return 1;
    }
    return dlen < t->rcv_mss || held >= 2u * t->rcv_mss || t->adv_wnd < held + 4u * t->rcv_mss;
}

/* TCP_QUICKACK: at once from here on (and what is held back now), or not */
void tcp_quickack(struct socket *s, int on)
{
    struct tcb *t = s->tcb;
    if (!t || t->state == LISTEN)
        return;
    t->quick = on ? QUICK : 0;
    if (on && t->ack_at)
        send_seg(t, t->snd_nxt, F_ACK, 0, 0);
}

static void tcp_rx_held(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len)
{
    if (len < sizeof(struct tcp_hdr))
        return;
    /* (not on lo: our own, summed a moment ago, as udp_rx) */
    if (!rx6.on && net_rx_pkt.iif != 1 && inet_checksum(seg, len, pseudo_sum(src, dst, IPPROTO_TCP, (uint16_t)len)) != 0)
        return;                         /* (IPv6's: checked by tcp6_rx) */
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

    uint32_t swnd;                      /* the peer's window, scaled (synchronized states) */
    int again = 0;
    struct tcb *t = find(src, sport, dst, dport);
    if (t && !cg_in(t->cg))
        return;                         /* (its cgroup's packet programs) */
    if (t && t->state == TIME_WAIT && !t->sock && !t->listener &&
        (flags & (F_SYN | F_ACK | F_RST)) == F_SYN && seq_lt(t->rcv_nxt, seq)) {
        /* a new connection from the same port, past all the old one sent
           (RFC 1122 4.2.2.13): the old one ends here, as on Linux.
           Dropped, it came again a second later */
        tcb_free(t);
        t = find(src, sport, dst, dport);
    }
    if (!t || t->state == CLOSED) {
        if (!(flags & F_RST))
            send_rst_for(src, dst, h, dlen);
        return;
    }

    if (t->state == LISTEN) {
        struct socket *l = t->sock;
        if (flags & F_RST)
            return;
        if (flags & F_ACK) {
            /* the last ACK of a handshake a cookie stood in for? */
            /* (only after it sent cookies, this step or the last, as
               Linux: always, a blind spoofer had a 2^-29 chance an ACK) */
            int sent = t->cookie_step && cookie_count() - (t->cookie_step - 1) <= 1;
            int mi = (flags & F_SYN) || !l || !sent ? -1 : cookie_check(dst, dport, src, sport, seq, ack);
            if (mi < 0) {
                send_rst_for(src, dst, h, dlen);
                return;
            }
            if (l->nq > l->backlog)
                return;                 /* the accept queue full: dropped, as Linux */
            struct tcb *c = tcb_new(1, t->cg);
            if (!c)
                return;
            c->lip = dst;
            c->lport = dport;
            c->rip = src;
            c->rport = sport;
            from_rx6(c);
            c->iss = ack - 1;
            c->snd_una = c->snd_nxt = c->snd_max = ack;
            c->irs = seq - 1;
            c->rcv_nxt = seq;
            c->snd_wnd = wnd;
            c->mss = cookie_mss[mi];
            opts_from(c, l);
            c->state = ESTABLISHED;
            c->listener = l;
            enqueue_accept(c);
            t = c;                      /* and the rest of the segment as on any connection */
            goto synchronized;
        }
        if (!(flags & F_SYN))
            return;
        if (!l || l->nq > l->backlog)   /* (one more than listen said, as Linux) */
            return;                     /* the accept queue full: the peer will retry */
        if (t->nsyn > 0 && t->nsyn >= l->backlog) {    /* too many half-open (a SYN flood?): a cookie */
            t->cookie_step = cookie_count() + 1;
            send_cookie(src, dst, sport, dport, seq, seg + sizeof *h, hl - sizeof *h);
            return;
        }
        struct tcb *c = tcb_new(0, t->cg);
        if (!c)
            return;
        c->state = SYN_RCVD;
        c->lip = dst;
        c->lport = dport;
        c->rip = src;
        c->rport = sport;
        from_rx6(c);
        c->irs = seq;
        c->rcv_nxt = seq + 1;
        c->snd_wnd = wnd;
        c->listener = l;
        opts_from(c, l);
        c->stuck_since = ticks;
        t->nsyn++;
        int pws = parse_mss(c, seg + sizeof *h, hl - sizeof *h);
        c->ws_offer = pws >= 0;         /* (our SYN-ACK offers one only if the SYN did) */
        c->sack_offer = c->sack_ok = c->sack_ok && net_nif()->tcp_sack != 0;
        set_wscale(c, pws);
        set_iss(c);
        arm(c);
        send_seg(c, c->iss, F_SYN | F_ACK, 0, 0);
        return;
    }

    t->segs_in++;
    if (flags & F_ACK)
        t->ack_in_at = ticks;
    if (dlen) {
        t->data_segs_in++;
        if (ticks > t->data_in_at + RTO_MIN)
            t->quick = QUICK;           /* (idle, or its sender's timer: it may send one and wait) */
        t->data_in_at = ticks;
        if (dlen > t->rcv_mss)
            t->rcv_mss = (uint16_t)dlen;
    }
    /* (crossed: its SYN-ACK as if its SYN had not come. It knows our number:
       should that SYN have been another's, forged, this one counts) */
    if (t->state == SYN_SENT || (crossed(t) && (flags & (F_SYN | F_ACK | F_RST)) == (F_SYN | F_ACK) && ack == t->iss + 1)) {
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
        t->sack_ok = 0;
        set_wscale(t, parse_mss(t, seg + sizeof *h, hl - sizeof *h));
        t->sack_ok = t->sack_ok && t->sack_offer;
        if (flags & F_ACK) {
            rtt_handshake(t);
            t->snd_una = ack;
            t->snd_wnd = wnd;
            t->rto_at = 0;
            t->retries = 0, t->soft_err = 0;
            t->state = ESTABLISHED;
            send_seg(t, t->snd_nxt, F_ACK, 0, 0);
            wake(t);
            output(t);
        } else {                        /* its SYN alone: it is connecting to us too */
            t->state = SYN_RCVD;
            t->snd_wnd = wnd;
            t->rto_at = 0;
            t->retries = 0;
            arm(t);
            send_seg(t, t->iss, F_SYN | F_ACK, 0, 0);
        }
        return;
    }

    /* synchronized states. RFC 5961 first: a RST resets only at exactly
       the next sequence number; elsewhere in the window it, or a SYN
       anywhere, gets a challenge ACK (a real peer that lost the
       connection answers it with a RST we take). A RST anywhere in the
       window did before: a blind attacker needed a few guesses. */
    swnd = (uint32_t)wnd << t->snd_wscale;     /* (no SYN from here on) */
    if (flags & F_RST) {
        if (t->state == TIME_WAIT && net_nif()->tcp_rfc1337)
            return;                     /* (RFC 1337's hazard: TIME_WAIT kept, as Linux's tcp_rfc1337) */
        uint32_t rmax = (uint32_t)MAX_WINDOW << t->rcv_wscale;
        uint32_t rwnd = rbuf_free(t) > rmax ? rmax : rbuf_free(t);
        if (seq != t->rcv_nxt) {
            if (seq_lt(t->rcv_nxt, seq) && seq_lt(seq, t->rcv_nxt + rwnd))
                oow_ack(t);
            return;
        }
        if (t->state == SYN_RCVD) {
            if (crossed(t))
                t->err = ECONNRESET;
            half_open_gone(t);
            to_closed(t);
            return;
        }
        /* (as Linux's tcp_reset: in CLOSE_WAIT the peer had said it was done:
           EPIPE, the next send's SIGPIPE too. Our own FIN sent and its answer
           still to come is an error as well: it read as the answer's end) */
        t->err = t->state == CLOSE_WAIT ? EPIPE : t->state == TIME_WAIT ? 0 : ECONNRESET;
        to_closed(t);
        return;
    }
    if (flags & F_SYN) {
        if (t->state == SYN_RCVD && seq == t->irs && !(flags & F_ACK))
            send_seg(t, t->iss, F_SYN | F_ACK, 0, 0);   /* its SYN again: our SYN-ACK was lost */
        else
            oow_ack(t);
        return;
    }
    if (!(flags & F_ACK))
        return;

synchronized:
    swnd = (uint32_t)wnd << t->snd_wscale;     /* (a cookie's connection comes in here: unscaled) */
    /* in the window? Trim what we have */
    if (seq_lt(seq, t->rcv_nxt)) {
        uint32_t dup = t->rcv_nxt - seq;
        came_twice(t, seq, dup < dlen ? t->rcv_nxt : seq + (uint32_t)dlen);
        if (dup > dlen) {
            /* entirely old: a retransmission. ACK it (with data at once,
               as Linux: no loop of ACKs answering ACKs) */
            if (dlen)
                send_seg(t, t->snd_nxt, F_ACK, 0, 0);
            else
                oow_ack(t);
            return;
        }
        again = dlen && dup == dlen;    /* (our ACK of the last one lost: that ACK again, below) */
        data += dup;
        dlen -= dup;
        seq += dup;
    }
    if (seq != t->rcv_nxt) {            /* ahead of us: one before it is late, or lost */
        t->ooo++;
        t->quick = QUICK;
        int kept = keep_ahead(t, seq, ack, data, dlen);
        if ((flags & F_FIN) && fin_past_gap(t, seq, ack, dlen))
            kept = 1;
        if (kept)
            send_seg(t, t->snd_nxt, F_ACK, 0, 0);       /* (at once, each time: three tell the sender) */
        else
            oow_ack(t);
        /* its ACK counts all the same (both ends sending, one's loss kept the other's recovery waiting) */
        if ((t->state == ESTABLISHED || t->state == CLOSE_WAIT) && seq - t->rcv_nxt < rbuf_free(t) && ack_ok(t, ack)) {
            take_ack(t, ack, swnd, dlen == 0 && !(flags & F_FIN), sack_rx(t, ack, seg + sizeof *h, hl - sizeof *h));
            output(t);
        }
        return;
    }
    t->heard_at = ticks;
    t->probes = 0;
    if (crossed(t)) {
        if (ack != t->iss + 1) {        /* (nothing that guesses ends what the program asked for) */
            send_rst_for(src, dst, h, dlen);
            return;
        }
        rtt_handshake(t);
        t->snd_una = ack;
        t->snd_wnd = swnd;
        t->rto_at = 0;
        t->retries = 0, t->soft_err = 0;
        t->state = ESTABLISHED;
        wake(t);
    }
    if (t->state == SYN_RCVD) {
        /* not the ACK of our SYN, or no listener left to take it (it was
           closed: the audit's H4, a fault on a null listener): the
           half-open connection goes, with a RST. A bad ACK left it alive
           before, so a blind attacker could go on guessing. */
        if (ack != t->iss + 1 || !t->listener || tcb_bufs(t) < 0) {
            send_rst_for(src, dst, h, dlen);
            half_open_gone(t);
            to_closed(t);
            return;
        }
        if (t->listener->nq > t->listener->backlog)
            return;                     /* the accept queue full: the peer will send it again */
        half_open_uncount(t);
        rtt_handshake(t);
        t->snd_una = ack;
        t->snd_wnd = swnd;
        t->rto_at = 0;
        t->retries = 0, t->soft_err = 0;
        t->state = ESTABLISHED;
        enqueue_accept(t);
    }
    /* RFC 5961's ACK check: of nothing we sent, or older than any window
       could have been: an ACK back, and the segment dropped (before, its
       data was taken whatever the ACK said) */
    if (!ack_ok(t, ack)) {
        oow_ack(t);
        return;
    }

    take_ack(t, ack, swnd, dlen == 0 && !(h->flags & (F_SYN | F_FIN)), sack_rx(t, ack, seg + sizeof *h, hl - sizeof *h));
    int fin_acked = t->fin_sent && t->snd_una == t->snd_nxt;
    if (fin_acked)
        orphan_slim(t);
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

    /* data for a connection its program closed (FIN sent, nobody to read
       it): a RST, and gone, as Linux (tcp_rcv_state_process, RCV_SHUTDOWN).
       The sender learns at once its data goes nowhere: its next send EPIPE */
    if (dlen && (!t->sock || t->closing) && (t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2)) {
        send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(t);
        return;
    }
    int need_ack = again, late = 0;     /* late: may be held back */
    if (dlen && (t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2)) {
        uint32_t n = rbuf_free(t);
        if (n > dlen)
            n = (uint32_t)dlen;
        if (!rbuf_room(t, t->rlen + n))
            n = t->rcap - t->rlen;
        ring_put(t->rbuf, t->rcap, t->rhead + t->rlen, data, n);
        t->rlen += n;
        t->rcv_nxt += n;
        t->bytes_in += n;
        if (n < dlen)
            flags &= (uint8_t)~F_FIN;   /* the FIN comes after what we dropped */
        late = !again && !t->nahead && n == dlen;
        take_ahead(t);
        need_ack = 1;
        wake(t);
    } else if (dlen) {
        need_ack = 1;
    }
    if (((flags & F_FIN) && seq + (uint32_t)dlen == t->rcv_nxt) || (t->fin_ahead && t->fin_at == t->rcv_nxt)) {
        t->fin_ahead = 0;
        t->nahead = 0;                  /* (nothing comes after a FIN) */
        t->rcv_nxt++;
        t->fin_rcvd = 1;
        need_ack = 1;
        late = 0;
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
    if (need_ack && (!late || ack_now(t, dlen)))
        send_seg(t, t->snd_nxt, F_ACK, 0, 0);
    else if (need_ack && !t->ack_at)
        t->ack_at = ticks + DELACK;
    output(t);
}

void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len)
{
    net_loop_defer(1);
    tcp_rx_held(src, dst, seg, len);
    net_loop_defer(0);
}

/* an IPv6 segment: its checksum here, then as IPv4's with the addresses
   folded (the ISN's and cookies' input) and rx6 saying the whole ones */
void tcp6_rx(const uint8_t *pkt, const uint8_t *l4, size_t len, int iif)
{
    const uint8_t *src = pkt + 8, *dst = pkt + 24;
    if (len < sizeof(struct tcp_hdr) || in6_is_mc(dst) ||
        (iif != 1 && inet_checksum(l4, len, pseudo6_sum(src, dst, IPPROTO_TCP, (uint32_t)len)) != 0))
        return;
    rx6.on = 1, rx6.iif = iif, rx6.src = src, rx6.dst = dst;
    net_loop_defer(1);
    tcp_rx_held(fold6(src), fold6(dst), l4, len);
    rx6.on = 0;
    net_loop_defer(0);
}

/* nothing sent and nothing heard for two round trips and a little, with
   something under way: a probe, rather than the timer's 200 ms at least
   and one segment a round trip after it. Not where the peer may be
   holding back its ACK: of a single segment, with nothing known to be
   missing. One, until something is heard; then the timer */
static int probe_due(const struct tcb *t)
{
    if (!net_nif()->tcp_early_retrans || !t->sack_ok || t->probed || !t->rto_at || !t->srtt_us ||
        t->loss == LOSS_TIMEOUT || !t->slen || !t->snd_wnd || t->snd_una == t->snd_max)
        return 0;
    if (!t->nsacked && !t->loss && !t->fin_sent && t->snd_max - t->snd_una <= t->mss)
        return 0;
    uint64_t since = t->moved_at > t->data_out_at ? t->moved_at : t->data_out_at;
    return ticks >= since + 2 + t->srtt_us / (1000000 / HZ / 2);
}

static void probe(struct tcb *t)
{
    t->probed = 1;
    if (t->loss == LOSS_FAST) {         /* what went again was lost again: all of it once more */
        t->high_rxt = t->snd_una;
        resend_first(t);
    } else if (t->nsacked) {            /* a gap, and too little after it to say so: it was lost */
        recover(t);
    } else {
        /* the last segment (a tail loss probe): what the peer says to it tells what it lacks */
        uint32_t out = t->snd_max - t->snd_una < t->slen ? t->snd_max - t->snd_una : t->slen;
        uint32_t n = out < t->mss ? out : t->mss;
        if (resend(t, t->snd_una + out - n, n)) {
            t->tlp = 1;
            t->tlp_end = t->snd_max;
        }
        t->rto_at = ticks + t->rto;
    }
    output(t);
}

/* SO_KEEPALIVE: nothing heard for TCP_KEEPIDLE seconds: a segment from
   before the window every TCP_KEEPINTVL, which a living peer answers with
   an ACK; after TCP_KEEPCNT without one (or TCP_USER_TIMEOUT) ETIMEDOUT */
static void keepalive(struct tcb *t)
{
    struct socket *s = t->sock;
    if (!t->heard_at)
        t->heard_at = ticks;
    uint64_t idle = (uint64_t)sockopt_num(s, IPPROTO_TCP, 4) * HZ, every = (uint64_t)sockopt_num(s, IPPROTO_TCP, 5) * HZ;
    if (ticks < t->heard_at + idle || (t->probes && ticks < t->probed_at + every))
        return;
    if (t->user_timeout ? t->probes && ticks >= t->heard_at + t->user_timeout
                        : t->probes >= sockopt_num(s, IPPROTO_TCP, 6)) {
        send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
        t->err = t->soft_err ? t->soft_err : ETIMEDOUT;
        to_closed(t);
        return;
    }
    t->probes++;
    t->probed_at = ticks;
    send_seg(t, t->snd_una - 1, F_ACK, 0, 0);
}

static void tcp_timer_held(void)
{
    struct tcb *t = tcbs;
    struct ns *was = net_ctx;
    while (t) {
        struct tcb *next = t->next;
        net_ctx = t->net;               /* (its segments go out in its namespace) */
        if (!t->sock && !t->listener && !t->loose && (t->state == TIME_WAIT || t->state == FIN_WAIT_2)) {
            t->loose = 1;               /* (deleted, the namespace took a minute to go, its interfaces with it) */
            net_put(t->net);
        }
        if (t->ack_at && ticks >= t->ack_at)
            send_seg(t, t->snd_nxt, F_ACK, 0, 0);
        if (t->dead_at && ticks >= t->dead_at &&
            (t->state == TIME_WAIT || (t->state == FIN_WAIT_2 && !t->sock))) {
            to_closed(t);
        } else if (!t->sock && !t->listener && t->orphan_until && ticks >= t->orphan_until &&
                   t->state != TIME_WAIT && t->state != FIN_WAIT_2) {
            send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);   /* (still sending after ORPHAN_TIME: given up) */
            to_closed(t);
        } else if (t->rto_at && ticks >= t->rto_at) {
            t->rto_at = 0;
            if (++t->retries > (connecting(t) && t->syncnt ? t->syncnt : MAX_RETRIES) ||
                (t->user_timeout && ticks >= t->stuck_since + t->user_timeout)) {
                t->err = t->soft_err ? t->soft_err : ETIMEDOUT;
                if (t->state == SYN_RCVD)
                    half_open_gone(t);
                to_closed(t);
            } else {
                t->rto = t->rto * 2 > RTO_MAX ? RTO_MAX : t->rto * 2;
                if (t->state == SYN_SENT || t->state == SYN_RCVD)
                    t->resent++;
                if (t->state == SYN_SENT) {
                    send_seg(t, t->iss, F_SYN, 0, 0);
                    arm(t);
                } else if (t->state == SYN_RCVD) {
                    send_seg(t, t->iss, F_SYN | F_ACK, 0, 0);
                    arm(t);
                } else {
                    /* go back to the oldest unacknowledged byte */
                    if (t->cwnd)
                        cwnd_loss(t, 1);
                    t->loss = LOSS_TIMEOUT;
                    t->recover = t->snd_max;
                    t->snd_nxt = t->snd_una;
                    if (t->retries > 1)
                        t->nsacked = 0;         /* (the peer may let go of what it had: RFC 2018) */
                    t->rtt_on = 0;              /* (Karn) */
                    t->tlp = 0;
                    t->dupacks = 0;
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
        } else if (probe_due(t)) {
            probe(t);
        } else if (t->out_blocked) {
            t->out_blocked = 0;
            output(t);                  /* (what the card had no room for) */
        } else if (!t->rto_at && t->slen > t->snd_nxt - t->snd_una && t->snd_wnd == 0 &&
                   (t->state == ESTABLISHED || t->state == CLOSE_WAIT)) {
            t->rto_at = ticks + t->rto;         /* probe the closed window later */
        } else if (t->sock && t->sock->o.keepalive && !t->slen && t->snd_una == t->snd_nxt &&
                   (t->state == ESTABLISHED || t->state == CLOSE_WAIT || t->state == FIN_WAIT_2)) {
            keepalive(t);
        }
        t = next;
    }
    net_ctx = was;
}

void tcp_timer(void)
{
    net_loop_defer(1);
    tcp_timer_held();
    net_loop_defer(0);
}

/* ---- the socket side ---- */

/* a port no socket of the type has (a bound one included) and, for a
   stream, no connection, in this namespace: from a random place in
   net.ipv4.ip_local_port_range (49152-65535 unless set) on (RFC
   6056's first algorithm). Sequential ports told an attacker the next
   one, and UDP's were not checked against bound sockets: a program bound
   to the next one took another's replies (the audit's UDP port hijack). */
uint16_t ephemeral_port(int type)
{
    struct ns *net = net_now();
    const uint32_t lo = (uint32_t)net_nif()->port_lo, span = (uint32_t)net_nif()->port_hi + 1 - lo;
    uint32_t start = (uint32_t)(random_u64() % span);
    for (uint32_t i = 0; i < span; i++) {
        uint16_t p = (uint16_t)(lo + (start + i) % span);
        int used = 0;
        for (struct socket *s = sock_first(); s && !used; s = s->next)
            if (s->domain == AF_INET && s->type == type && s->lport == p && s->net == net)
                used = 1;
        if (type == SOCK_STREAM)
            for (struct tcb *t = tcbs; t && !used; t = t->next)
                if (t->lport == p && t->net == net)
                    used = 1;
        if (!used)
            return p;
    }
    return 0;
}

/* t is freed: a shutdown or a connect to AF_UNSPEC called the connect off
   (ECONNRESET, told here), or it failed and another thread tried anew */
static int connect_lost(struct socket *s)
{
    int e = s->tcb || !s->err ? ECONNREFUSED : s->err;
    if (!s->tcb)
        s->err = 0;
    return -e;
}

/* a waited-for connect failed: the socket is as new, as Linux's (poll says POLLOUT and POLLHUP) */
static int connect_failed(struct socket *s)
{
    struct tcb *t = s->tcb;
    int e = t->err ? t->err : ECONNREFUSED;
    t->err = 0;
    tcp_disconnect(s);
    return -e;
}

int tcp_connect(struct socket *s, uint32_t ip, uint16_t port, int nonblock)
{
    if (s->tcb) {
        struct tcb *o = s->tcb;
        if (connecting(o))
            return -EALREADY;
        if (o->state != CLOSED || s->connected)
            return o->state == ESTABLISHED ? -EISCONN : -ECONNREFUSED;
        if (o->copying)
            return -EISCONN;            /* (what it had is being read still, or a write is not back yet) */
        /* a connect that failed (refused, timed out): its error once, if
           not taken yet (SO_ERROR, a nonblocking connect's), then the
           socket is closed again and may try anew, as Linux's TCP_CLOSE
           (systemd's test-resolved-stream connects until its server
           listens) */
        if (o->err) {
            int e = o->err;
            o->err = 0;
            return -e;
        }
        o->sock = 0;
        s->tcb = 0;
        tcb_free(o);
    }
    net_tx_opt.oif = s->o.bindif == 1 /* lo */ ? 0 : s->o.bindif;
    net_tx_mark = s->mark;
    net_fl = (struct net_flow){ .uid = s->uid, .proto = IPPROTO_TCP, .sport = s->lport, .dport = port, .tos = s->o.tos };
    if (s->bound4)
        net_fl.src[0] = (uint8_t)(s->lip >> 24), net_fl.src[1] = (uint8_t)(s->lip >> 16), net_fl.src[2] = (uint8_t)(s->lip >> 8),
        net_fl.src[3] = (uint8_t)s->lip;
    uint32_t src = net_src_for(ip);
    net_tx_opt.oif = 0;
    net_tx_mark = 0;
    net_fl = (struct net_flow){ 0 };
    if ((ip >> 28) == 14 || ((ip >> 24) == 127 ? !loopback_ok() : !src))
        return (ip >> 28) == 14 || (ip >> 24) == 127 ? -ENETUNREACH : net_noroute();
    if (s->bound4)
        src = s->lip;                   /* (bind's address: it was the route's, whatever bind had said) */
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_STREAM);
    if (!s->lport)
        return -EADDRNOTAVAIL;          /* (none free, as Linux) */
    struct tcb *t = tcb_new(1, s->cg);
    if (!t)
        return -ENOMEM;
    t->lport = s->lport;
    t->lip = src;
    t->rip = ip;
    t->rport = port;
    t->sock = s;
    s->err = 0;                         /* (the last connection's: tcp_disconnect) */
    t->state = SYN_SENT;
    opts_from(t, s);
    t->stuck_since = ticks;
    t->ws_offer = 1;                    /* (scaled only if the SYN-ACK has one too) */
    t->sack_offer = net_nif()->tcp_sack != 0;
    s->tcb = t;
    s->lip = t->lip;
    s->rip = ip;
    s->rport = port;
    set_iss(t);
    arm(t);
    send_seg(t, t->iss, F_SYN, 0, 0);
    if (nonblock)
        return -EINPROGRESS;
    uint64_t until = 0;
    while (connecting(t)) {
        int w = sock_wait(s, t, &until, 1);
        if (w < 0)
            return w == -EAGAIN ? -EINPROGRESS : w;     /* (it goes on, as Linux's) */
        if (s->tcb != t)
            return connect_lost(s);
    }
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT)
        return connect_failed(s);
    s->connected = 1;
    return 0;
}

/* a connection to an IPv6 address (not a mapped IPv4 one: tcp_connect) */
int tcp_connect6(struct socket *s, const uint8_t *a6, uint32_t scope, uint16_t port, int nonblock)
{
    if (s->tcb) {
        struct tcb *o = s->tcb;
        if (connecting(o))
            return -EALREADY;
        if (o->state != CLOSED || s->connected)
            return o->state == ESTABLISHED ? -EISCONN : -ECONNREFUSED;
        if (o->copying)
            return -EISCONN;            /* (what it had is being read still, or a write is not back yet) */
        if (o->err) {
            int e = o->err;
            o->err = 0;
            return -e;
        }
        o->sock = 0;
        s->tcb = 0;
        tcb_free(o);
    }
    uint8_t src6[16];
    if (!in6_is_any(s->lip6))
        memcpy(src6, s->lip6, 16);
    else {
        net_tx_mark = s->mark;
        net_fl = (struct net_flow){ .uid = s->uid, .proto = IPPROTO_TCP, .sport = s->lport, .dport = port, .tos = s->o.tclass6 };
        int ok = ip6_src_for(a6, scope ? (int)scope : s->o.bindif, src6);
        net_tx_mark = 0;
        net_fl = (struct net_flow){ 0 };
        if (!ok)
            return in6_is_ll(a6) && !scope ? -EINVAL : -ENETUNREACH;
    }
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_STREAM);
    if (!s->lport)
        return -EADDRNOTAVAIL;
    struct tcb *t = tcb_new(1, s->cg);
    if (!t)
        return -ENOMEM;
    t->v6 = 1;
    memcpy(t->lip6, src6, 16);
    memcpy(t->rip6, a6, 16);
    t->scope = in6_is_ll(a6) ? (int)scope : 0;
    t->lip = fold6(src6);
    t->rip = fold6(a6);
    t->lport = s->lport;
    t->rport = port;
    t->sock = s;
    s->err = 0;                         /* (the last connection's: tcp_disconnect) */
    t->state = SYN_SENT;
    opts_from(t, s);
    t->stuck_since = ticks;
    t->ws_offer = 1;
    t->sack_offer = net_nif()->tcp_sack != 0;
    s->tcb = t;
    s->in6 = 1;
    memcpy(s->lip6, src6, 16);
    memcpy(s->rip6, a6, 16);
    s->scope6 = (uint32_t)t->scope;
    s->rport = port;
    set_iss(t);
    arm(t);
    send_seg(t, t->iss, F_SYN, 0, 0);
    if (nonblock)
        return -EINPROGRESS;
    uint64_t until = 0;
    while (connecting(t)) {
        int w = sock_wait(s, t, &until, 1);
        if (w < 0)
            return w == -EAGAIN ? -EINPROGRESS : w;     /* (it goes on, as Linux's) */
        if (s->tcb != t)
            return connect_lost(s);
    }
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT)
        return connect_failed(s);
    s->connected = 1;
    return 0;
}

/* the families a listening socket takes: an AF_INET one IPv4; an AF_INET6
   one bound to an IPv6 address, or IPV6_V6ONLY, IPv6; to a mapped IPv4
   address IPv4; to :: both */
static int acc_of(struct socket *s)
{
    if (!s->v6)
        return ACC4;
    if (s->in6 || s->ghost)
        return ACC6;
    return s->lip ? ACC4 : ACC4 | ACC6;
}

int tcp_listen(struct socket *s, int backlog)
{
    if (s->tcb && s->tcb->state != LISTEN)
        return -EINVAL;
    if (backlog < 0 || backlog > net_nif()->somaxconn)      /* (a negative one: the most, as Linux) */
        backlog = net_nif()->somaxconn;
    s->backlog = backlog;
    if (s->tcb)
        return 0;
    if (!s->lport)
        s->lport = ephemeral_port(SOCK_STREAM);
    if (!s->lport)
        return -EADDRINUSE;
    int acc = acc_of(s);
    for (struct tcb *o = tcbs; o; o = o->next)
        if (o->state == LISTEN && o->lport == s->lport && o->net == s->net &&
            !(o->sock && (sock_shares(o->sock, s) ||
                          (o->sock->o.bindif && s->o.bindif && o->sock->o.bindif != s->o.bindif))) &&
            (((o->acc & acc & ACC4) && (o->lip == s->lip || !o->lip || !s->lip)) ||
             ((o->acc & acc & ACC6) && (in6_eq(o->lip6, s->lip6) || in6_is_any(o->lip6) || in6_is_any(s->lip6)))))
            return -EADDRINUSE;
    struct tcb *t = tcb_new(0, s->cg);
    if (!t)
        return -ENOMEM;
    t->state = LISTEN;
    opts_from(t, s);
    t->acc = (uint8_t)acc;
    memcpy(t->lip6, s->lip6, 16);
    t->lip = acc == ACC6 ? 0 : s->lip;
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
    uint64_t until = 0;
    while (!s->acceptq) {
        if (nonblock) {
            *err = EAGAIN;
            return 0;
        }
        int w = sock_wait(s, s, &until, 0);
        if (w >= 0 && !s->listening)
            w = -EINVAL;                /* (shut down meanwhile) */
        if (w < 0) {
            *err = -w;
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

/* an accepted connection no socket could be made for: reset and gone */
void tcp_abandon(struct tcb *t)
{
    net_loop_defer(1);
    send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
    to_closed(t);
    net_loop_defer(0);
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
    s->in6 = t->v6;
    memcpy(s->lip6, t->lip6, 16);
    memcpy(s->rip6, t->rip6, 16);
    s->scope6 = (uint32_t)t->scope;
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

/* /proc/net/tcp: the bytes sent and not acknowledged (with those not sent yet), and those not read */
void tcp_proc_queues(struct tcb *t, uint32_t *tx, uint32_t *rx)
{
    *tx = t->slen;
    *rx = t->rlen;
}

uint32_t tcp_uid(struct tcb *t)
{
    return t->uid;
}

/* net's connections without a socket, one after another (at 0: the first) */
struct tcb *tcp_unowned(struct tcb *at, struct ns *net, int six)
{
    for (at = at ? at->next : tcbs; at; at = at->next)
        if (!at->sock && at->net == net && (at->sock6 != 0) == six)
            break;
    return at;
}

/* an IPv6 connection's addresses (1), or 0: IPv4's (tcp_endpoints) */
int tcp_endpoints6(struct tcb *t, uint8_t *lip6, uint8_t *rip6)
{
    if (!t->v6 && !(t->state == LISTEN && t->acc == ACC6))
        return 0;
    memcpy(lip6, t->lip6, 16);
    memcpy(rip6, t->rip6, 16);
    return 1;
}

void tcp_endpoints(struct tcb *t, uint32_t *lip, uint16_t *lport, uint32_t *rip, uint16_t *rport)
{
    *lip = t->lip;
    *lport = t->lport;
    *rip = t->rip;
    *rport = t->rport;
}

/* n bytes from v, a user's pieces, or from buf, the kernel's. A user's copy
   may sleep (a page not there yet): its place, after what is in the ring,
   stays free meanwhile whatever is acknowledged; another writer waits, as
   Linux's does for the socket's lock, a nonblocking one too (it was told
   there is room) */
static long send_from(struct socket *s, const char *buf, const struct seg *v, long cnt, uint64_t n, int nonblock)
{
    struct tcb *t;
    uint64_t done = 0, until = 0;
    while ((t = s->tcb) && connecting(t)) {     /* (as Linux: a send waits for the connection) */
        if (nonblock)
            return -EAGAIN;
        int w = sock_wait(s, t, &until, 1);
        if (w < 0)
            return w;
    }
    if (!t || t->state == LISTEN || (!n && t->state != ESTABLISHED && t->state != CLOSE_WAIT)) {
        sock_sigpipe();
        return -EPIPE;
    }
    while (done < n) {
        if (s->tcb != t)                /* (over a sleep: another thread connected it anew; t is freed) */
            return done ? (long)done : -EPIPE;
        if (t->writing) {
            if (buf && nonblock)
                return done ? (long)done : -EAGAIN;
            t->writers++;
            t->copying++;               /* (t stays) */
            int w = sleep_on(t);
            copy_end(t);
            t->writers--;
            if (w < 0)
                return done ? (long)done : -EINTR;
            continue;
        }
        if (t->err) {
            int e = t->err;
            t->err = 0;
            if (e == EPIPE && !done)
                sock_sigpipe();
            return done ? (long)done : -e;
        }
        if ((t->state != ESTABLISHED && t->state != CLOSE_WAIT) || t->fin_wanted || s->shut_wr) {
            sock_sigpipe();
            return done ? (long)done : -EPIPE;
        }
        uint32_t room = SBUF - t->slen, want = n - done < room ? (uint32_t)(n - done) : room;
        kfree(ring_room(&t->sbuf, &t->shead, &t->scap, t->slen, t->slen + want, SBUF));
        if (room > t->scap - t->slen)   /* (nobody sleeps in a copy into it: writing is 0) */
            room = t->scap - t->slen;
        if (!room) {
            output(t);                  /* (what is in the buffer goes before we wait for room) */
            if (nonblock)
                return done ? (long)done : -EAGAIN;
            int w = sock_wait(s, t, &until, 1);
            if (w < 0)
                return done ? (long)done : w;
            continue;
        }
        uint32_t k = n - done < room ? (uint32_t)(n - done) : room;
        if (k > SEND_PIECE)
            k = SEND_PIECE;
        uint32_t at = (t->shead + t->slen) & (t->scap - 1), k1 = t->scap - at < k ? t->scap - at : k;
        if (buf) {                      /* (nothing sleeps from the look at the room on) */
            ring_put(t->sbuf, t->scap, at, (const uint8_t *)buf + done, k);
        } else {
            t->writing = 1;
            t->copying++;
            long e = seg_copy(v, cnt, done, (char *)t->sbuf + at, k1, 0);
            if (!e)
                e = seg_copy(v, cnt, done + k1, (char *)t->sbuf, k - k1, 0);
            copy_end(t);
            t->writing = 0;
            if (t->writers)
                wakeup(t);
            if (e) {
                output(t);
                return done ? (long)done : e;
            }
            if (t->err || (t->state != ESTABLISHED && t->state != CLOSE_WAIT) || t->fin_wanted || s->shut_wr)
                continue;               /* (ended meanwhile: said above) */
        }
        if (!t->slen)
            t->stuck_since = ticks;
        t->slen += k;
        done += k;
        if (k == SEND_PIECE && done < n)
            output(t);                  /* (a long write: the peer has work before all of it is copied) */
    }
    output(t);                          /* once for the whole write: segments of an MSS, whatever the pieces copied */
    return (long)done;
}

long tcp_send(struct socket *s, const char *buf, uint64_t n, int nonblock)
{
    return send_from(s, buf, 0, 0, n, nonblock);
}

long tcp_send_user(struct socket *s, const struct seg *v, long cnt, uint64_t n, int nonblock)
{
    return send_from(s, 0, v, cnt, n, nonblock);
}

/* until there is something for a read of n bytes: 1; 0 at the end; or an error */
static int rx_wait(struct socket *s, uint64_t n, int nonblock)
{
    struct tcb *t = s->tcb;
    if (!t && s->err) {                 /* (tcp_disconnect's, once) */
        int e = s->err;
        s->err = 0;
        return -e;
    }
    if (!t || t->state == LISTEN)
        return !t && s->shut_rd ? 0 : -ENOTCONN;
    uint64_t until = 0;
    uint32_t want = n < 1 ? 1 : n < RBUF / 2 ? (uint32_t)n : RBUF / 2;      /* SO_RCVLOWAT: as much, or what the call asks */
    if (want > (uint32_t)(s->o.rcvlowat ? s->o.rcvlowat : 1))
        want = s->o.rcvlowat ? (uint32_t)s->o.rcvlowat : 1;
    while (t->rlen < want) {
        if (t->rlen && (nonblock || t->err || t->fin_rcvd || t->state == CLOSED || s->shut_rd))
            break;
        if (t->err) {
            int e = t->err;
            t->err = 0;
            return -e;
        }
        if (t->state == CLOSED && t->snd_una == t->iss && !s->shut_rd)
            return -ENOTCONN;           /* (refused: there never was a connection to end) */
        if (t->fin_rcvd || t->state == CLOSED || s->shut_rd)
            return 0;
        if (nonblock)
            return -EAGAIN;
        int w = sock_wait(s, t, &until, 0);
        if (s->tcb != t)                /* (another thread connected it anew, or it listens no more: t is freed) */
            return w < 0 ? w : -EPIPE;  /* (EPIPE: as Linux after a disconnect) */
        if (w < 0 && t->rlen)
            break;
        if (w < 0)
            return w;
    }
    return 1;
}

/* k bytes read: their room is free */
static void rx_took(struct tcb *t, uint32_t k)
{
    uint32_t before = t->adv_wnd - (t->rcv_nxt - t->acked_to);     /* (what of it is left) */
    t->rhead = (t->rhead + k) & (t->rcap - 1);
    t->rlen -= k;
    t->taken += k;
    /* the window opened noticeably: tell the peer. Of the most it can
       be: unscaled that is 65535, always under a quarter of RBUF, and
       every read sent an ACK */
    uint32_t most = (uint32_t)MAX_WINDOW << t->rcv_wscale;
    if (most > RBUF)
        most = RBUF;
    if ((int32_t)before < (int32_t)(most / 4) && rbuf_free(t) >= most / 2 && t->state != CLOSED)
        send_seg(t, t->snd_nxt, F_ACK, 0, 0);
}

long tcp_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek)
{
    int w = rx_wait(s, n, nonblock);
    if (w <= 0)
        return w;
    struct tcb *t = s->tcb;
    uint32_t k = n < t->rlen ? (uint32_t)n : t->rlen;
    uint32_t k1 = t->rcap - t->rhead < k ? t->rcap - t->rhead : k;
    memcpy(buf, t->rbuf + t->rhead, k1);
    memcpy(buf + k1, t->rbuf, k - k1);
    if (!peek)
        rx_took(t, k);
    return (long)k;
}

/* The copy may sleep (a page not there yet). What is unread keeps its
   place in the ring meanwhile, whatever comes in; only another reader can
   take it: then what was copied is not ours, and it starts over. A bad
   address: nothing is taken */
long tcp_recv_user(struct socket *s, const struct seg *v, long cnt, uint64_t at, uint64_t n, int nonblock, int flags)
{
    for (;;) {
        int w = rx_wait(s, n, nonblock);
        if (w <= 0)
            return w;
        struct tcb *t = s->tcb;
        uint32_t k = n < t->rlen ? (uint32_t)n : t->rlen;
        if (flags & MSG_TRUNC) {        /* (wanted gone, not copied: as Linux's tcp(7)) */
            if (!(flags & MSG_PEEK))
                rx_took(t, k);
            return (long)k;
        }
        uint32_t k1 = t->rcap - t->rhead < k ? t->rcap - t->rhead : k;
        uint64_t was = t->taken;
        char *ring = (char *)t->rbuf;   /* (it may grow meanwhile, and move: this one stays until copy_end) */
        t->copying++;
        long e = seg_copy(v, cnt, at, ring + t->rhead, k1, 1);
        if (!e)
            e = seg_copy(v, cnt, at + k1, ring, k - k1, 1);
        copy_end(t);
        if (t->taken != was)
            continue;
        if (e)
            return e;
        if (!(flags & MSG_PEEK))
            rx_took(t, k);
        return (long)k;
    }
}

static void drop_unaccepted(struct socket *s);

/* 0, or ENOTCONN: marked and told of all the same, as Linux */
int tcp_shutdown(struct socket *s, int how)
{
    struct tcb *t = s->tcb;
    if (t && t->state == LISTEN) {
        if (how == 1)
            return 0;
        net_loop_defer(1);              /* it listens no more (Linux's tcp_disconnect); it may again */
        s->listening = 0;
        s->tcb = 0;
        t->sock = 0;
        drop_unaccepted(s);
        to_closed(t);
        wakeup(s);
        sock_poll_wake(s);
        net_loop_defer(0);
        return 0;
    }
    if (t && t->state == SYN_SENT)
        return tcp_disconnect(s);       /* (the connect is called off; who waits for it has ECONNRESET, as on Linux) */
    int none = !t || t->state == CLOSED || t->state == TIME_WAIT;
    if (how == 0 || how == 2)
        s->shut_rd = 1;
    if ((how == 1 || how == 2) && t && !t->fin_wanted) {
        t->fin_wanted = 1;
        output(t);
    }
    if (how == 1 || how == 2)
        s->shut_wr = 1;
    if (t)
        wake(t);
    else
        sock_poll_wake(s);
    return none ? -ENOTCONN : 0;
}

/* SO_LINGER with a time, before the last close of s: the FIN goes after
   what is still to send, and close waits until the peer has acknowledged
   it all, for that time at most, or a signal (as Linux's
   sk_stream_wait_close: close is 0 in each case, a nonblocking socket's
   too, and what is left is sent after). Only close(2) and dup2 come here:
   a process that ends does not wait */
void tcp_linger(struct socket *s)
{
    struct tcb *t = s->tcb;
    if (!s->o.linger || !s->o.linger_s || !t || t->rlen || t->state == LISTEN || t->state == SYN_SENT)
        return;                         /* (unread data: tcp_close resets) */
    uint64_t until = s->o.linger_s < 0 ? 0 : ticks + (uint64_t)s->o.linger_s * HZ + 1;     /* (an unsigned time: ever) */
    t->closing = 1;                     /* (t stays: it has its socket) */
    t->fin_wanted = 1;
    output(t);
    while ((t->state == ESTABLISHED || t->state == CLOSE_WAIT || t->state == FIN_WAIT_1 || t->state == CLOSING ||
            t->state == LAST_ACK) && (!until || ticks < until))
        if (sleep_until(t, until) < 0)
            break;
}

/* TCP_INFO: struct tcp_info as of Linux 5.19 (to tcpi_rehash; a reader
   sees by the length what a kernel knows). In segments where Linux has
   segments. 0: what is not measured here (delivery rate, busy times,
   the receiver's round trip; no ECN) */
struct tcp_info_k {
    uint8_t state, ca_state, retransmits, probes, backoff, options, wscale, app_limited;
    uint32_t rto, ato, snd_mss, rcv_mss, unacked, sacked, lost, retrans, fackets;
    uint32_t last_data_sent, last_ack_sent, last_data_recv, last_ack_recv;
    uint32_t pmtu, rcv_ssthresh, rtt, rttvar, snd_ssthresh, snd_cwnd, advmss, reordering, rcv_rtt, rcv_space, total_retrans;
    uint64_t pacing_rate, max_pacing_rate, bytes_acked, bytes_received;
    uint32_t segs_out, segs_in, notsent_bytes, min_rtt, data_segs_in, data_segs_out;
    uint64_t delivery_rate, busy_time, rwnd_limited, sndbuf_limited;
    uint32_t delivered, delivered_ce;
    uint64_t bytes_sent, bytes_retrans;
    uint32_t dsack_dups, reord_seen, rcv_ooopack, snd_wnd, rcv_wnd, rehash;
};
_Static_assert(sizeof(struct tcp_info_k) == TCP_INFO_SIZE, "struct tcp_info");

void tcp_info(struct socket *s, void *out)
{
    struct tcp_info_k i;
    struct tcb *t = s->tcb;
    memset(&i, 0, sizeof i);
    i.state = (uint8_t)(t ? tcp_state_code(t) : 7);
    i.pacing_rate = i.max_pacing_rate = ~0ull;          /* (not paced) */
    i.reordering = 3;
    if (t && t->state == LISTEN) {      /* (its accept queue and that one's bound, as Linux) */
        i.unacked = (uint32_t)s->nq;
        i.sacked = (uint32_t)s->backlog;
        memcpy(out, &i, sizeof i);
        return;
    }
    i.rto = (t ? t->rto : RTO_INIT) * (1000000 / HZ);
    i.snd_mss = t ? t->mss : MSS_DEFAULT;
    i.rcv_mss = t && t->rcv_mss ? t->rcv_mss : MSS_DEFAULT;
    i.snd_cwnd = t && t->cwnd ? t->cwnd / t->mss : 10;
    i.snd_ssthresh = t && t->cwnd && t->ssthresh != 0xFFFFFFFFu ? t->ssthresh / t->mss : 0x7FFFFFFF;
    i.rcv_ssthresh = i.rcv_space = RBUF;
    if (t) {
        uint32_t out_now = t->snd_nxt - t->snd_una, data = t->fin_sent && out_now ? out_now - 1 : out_now;
        i.ca_state = t->retries && t->state != SYN_SENT && t->state != SYN_RCVD ? 4 : t->loss == LOSS_FAST ? 3 : 0;       /* TCP_CA_Loss, _Recovery, _Open */
        i.retransmits = i.backoff = (uint8_t)t->retries;
        i.probes = (uint8_t)t->probes;
        i.options = (uint8_t)((t->rcv_wscale ? 4 : 0) | (t->sack_ok ? 2 : 0));     /* TCPI_OPT_WSCALE, _SACK */
        i.sacked = (sacked_before(t, t->snd_max) + t->mss - 1) / t->mss;
#if defined __BYTE_ORDER__ && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        i.wscale = (uint8_t)(t->snd_wscale << 4 | t->rcv_wscale);      /* (two bit fields: the first is the high one) */
#else
        i.wscale = (uint8_t)(t->rcv_wscale << 4 | t->snd_wscale);
#endif
        i.unacked = (out_now + t->mss - 1) / t->mss;
        i.lost = (t->snd_max - t->snd_nxt + t->mss - 1) / t->mss;      /* (go-back-N: to be sent again) */
        i.unacked += i.lost;
        i.last_data_sent = (uint32_t)((ticks - t->data_out_at) * (1000 / HZ));
        i.last_data_recv = (uint32_t)((ticks - t->data_in_at) * (1000 / HZ));
        i.last_ack_recv = (uint32_t)((ticks - t->ack_in_at) * (1000 / HZ));
        struct ns *was = net_ctx;
        net_ctx = t->net;
        i.advmss = t->v6 ? mss_to6(t->rip6, t->scope) : mss_to(t->rip);
        net_ctx = was;
        i.pmtu = i.advmss + (t->v6 ? 60 : 40);
        if (t->maxseg && i.advmss > (uint32_t)t->maxseg)
            i.advmss = (uint32_t)t->maxseg;
        i.rtt = t->srtt_us, i.rttvar = t->rttvar_us, i.min_rtt = t->min_rtt_us;
        i.ato = DELACK * (1000000 / HZ);
        i.total_retrans = t->resent;
        i.bytes_acked = t->bytes_acked, i.bytes_received = t->bytes_in;
        i.bytes_sent = t->bytes_out, i.bytes_retrans = t->bytes_resent;
        i.segs_out = t->segs_out, i.segs_in = t->segs_in;
        i.data_segs_out = t->data_segs_out, i.data_segs_in = t->data_segs_in;
        i.notsent_bytes = t->slen > data ? t->slen - data : 0;
        i.dsack_dups = t->dsacks;
        i.rcv_ooopack = t->ooo;
        i.snd_wnd = t->snd_wnd, i.rcv_wnd = t->adv_wnd;
    }
    memcpy(out, &i, sizeof i);
}

/* a listener's connections nobody accepted, or half open */
static void drop_unaccepted(struct socket *s)
{
    while (s->acceptq) {
        struct tcb *c = s->acceptq;
        s->acceptq = c->qnext;
        c->listener = 0;
        send_seg(c, c->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(c);
    }
    /* half-open ones: reset now, as Linux does. Left with no listener,
       their last ACK found none (the audit's H4). Looked for from the
       start each time. (What goes to ourselves waits until tcp_close
       ends: net_loop_defer; handled at once, a RST already queued could
       free a connection, or t, while this still used it: the second
       audit's C1.) */
    for (;;) {
        struct tcb *c = tcbs;
        while (c && c->listener != s)
            c = c->next;
        if (!c)
            break;
        c->listener = 0;
        send_seg(c, c->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(c);
    }
    s->nq = 0;
}

static void tcp_close_held(struct socket *s)
{
    struct tcb *t = s->tcb;
    s->tcb = 0;
    drop_unaccepted(s);
    if (!t)
        return;
    t->sock = 0;
    if (s->o.linger && !s->o.linger_s && t->state != LISTEN && t->state != SYN_SENT && t->state != CLOSED) {
        if (t->state != TIME_WAIT)      /* SO_LINGER of 0 seconds: a reset, nothing kept */
            send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(t);
        return;
    }
    switch (t->state) {
    case LISTEN:
    case SYN_SENT:
    case CLOSED:
        to_closed(t);
        return;
    case ESTABLISHED:
    case CLOSE_WAIT:
        if (t->rlen || (t->slen && orphans_full())) {
            /* unread data: abort, as Linux does; and with too many such
               (Linux's tcp_max_orphans): a remote peer advertising a
               zero window, taking a byte a probe, kept every closed
               connection's 128 KiB for ever (the second audit) */
            send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
            to_closed(t);
            return;
        }
        t->fin_wanted = 1;
        t->orphan_until = ticks + ORPHAN_TIME;
        orphan_slim(t);
        output(t);
        return;
    case SYN_RCVD:                      /* (crossed: not yet a connection) */
        send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
        to_closed(t);
        return;
    case FIN_WAIT_2:
        t->dead_at = ticks + 60 * HZ;
        orphan_slim(t);
        return;
    default:
        orphan_slim(t);
        return;                         /* finishing on its own */
    }
}

void tcp_close(struct socket *s)
{
    net_loop_defer(1);
    tcp_close_held(s);
    net_loop_defer(0);
}

/* connect to AF_UNSPEC (Linux's tcp_disconnect): the connection is reset,
   what it had is gone, and the socket may connect or listen anew (Linux
   7.3 lets one that did the one not do the other any more; 6.18 does).
   Those asleep in a read, write or connect of it are told. 0 or -errno */
int tcp_disconnect(struct socket *s)
{
    struct tcb *t = s->tcb;
    if (t && t->copying)
        return -EBUSY;                  /* (a read or write is in the middle of its bytes: they stay) */
    if (t && t->state == LISTEN) {
        tcp_shutdown(s, 2);
    } else if (t) {
        net_loop_defer(1);
        int was = t->state;
        if (was == ESTABLISHED || was == CLOSE_WAIT || was == FIN_WAIT_1 || was == FIN_WAIT_2 || was == SYN_RCVD)
            send_seg(t, t->snd_nxt, F_RST | F_ACK, 0, 0);
        if (was != CLOSED && was != TIME_WAIT)
            s->err = ECONNRESET;
        wake(t);
        t->sock = 0;
        s->tcb = 0;
        if (was == TIME_WAIT)
            orphan_slim(t);             /* (it waits on, without us) */
        else
            to_closed(t);
        net_loop_defer(0);
    }
    s->shut_rd = s->shut_wr = 0;
    return 0;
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
        return POLLOUT | POLLHUP | (s->err ? POLLERR : 0) | (s->shut_rd ? POLLIN | SK_RDHUP : 0);
    int over = t->state == CLOSED, rd = t->fin_rcvd || s->shut_rd || over, wr = s->shut_wr || over;
    uint32_t low = !s->o.rcvlowat ? 1 : s->o.rcvlowat < RBUF / 2 ? (uint32_t)s->o.rcvlowat : RBUF / 2;
    if (t->rlen >= low)
        ev |= POLLIN;
    if (rd)
        ev |= POLLIN | SK_RDHUP;
    if (rd && wr)
        ev |= POLLHUP;
    if (t->err)
        ev |= POLLERR;
    if (wr || ((t->state == ESTABLISHED || t->state == CLOSE_WAIT) && t->slen < SBUF))
        ev |= POLLOUT;                  /* (shut down: a write says EPIPE at once) */
    return ev;
}

/* SIOCINQ: received, not read; SIOCOUTQ: sent, not yet acknowledged, and unsent */
long tcp_queued(struct socket *s, int out)
{
    struct tcb *t = s->tcb;
    if (!t)
        return 0;
    return out ? (long)t->slen : (long)t->rlen;
}
