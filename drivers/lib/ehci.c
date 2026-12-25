/* ehci: a USB 2.0 host controller (EHCI, revision 1.0) for usb.c, the
   specification's names: capability and operational registers, the
   asynchronous schedule (a ring of queue heads: control and bulk) and the
   periodic one (a frame list; here every frame reaches one chain of
   interrupt queue heads), queue element transfer descriptors (qTDs).
   High-speed devices on its ports; full and low speed ones behind a
   high-speed hub through the hub's transaction translator (split
   transactions); a full or low speed device on a root port belongs to a
   companion controller, which this leaves alone. */
#define _GNU_SOURCE
#include "usbhc.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_PORTS 15
#define BULK_BUF 65536                  /* a bulk transfer's bounce buffer */
#define QTDS 6                          /* an endpoint's qTDs: control 3; bulk 4 of 16 KiB */
#define QTD_DUMMY QTDS                  /* (one more: where a short packet ends the queue) */

/* operational registers */
enum { USBCMD = 0x00, USBSTS = 0x04, USBINTR = 0x08, FRINDEX = 0x0C, CTRLDSSEGMENT = 0x10,
       PERIODICLISTBASE = 0x14, ASYNCLISTADDR = 0x18, CONFIGFLAG = 0x40, PORTSC0 = 0x44 };
#define PORTSC(p) (PORTSC0 + 4 * ((p) - 1))
/* PORTSC bits */
#define P_CONNECT 1u
#define P_CONNECT_CHANGE 2u
#define P_ENABLE 4u
#define P_ENABLE_CHANGE 8u
#define P_OVER_CURRENT_CHANGE 0x20u
#define P_RESET 0x100u
#define P_POWER 0x1000u
#define P_OWNER 0x2000u
#define P_CHANGES (P_CONNECT_CHANGE | P_ENABLE_CHANGE | P_OVER_CURRENT_CHANGE)
/* qTD token */
#define T_ACTIVE 0x80u
#define T_HALTED 0x40u
#define T_ERRORS 0x38u                  /* data buffer error, babble, transaction error */
#define T_IOC (1u << 15)
#define T_DT (1u << 31)
#define PID_OUT 0u
#define PID_IN 1u
#define PID_SETUP 2u
#define LINK_T 1u                       /* a link's terminate bit */
#define LINK_QH 2u                      /* (type: a queue head) */

/* a queue head (32-byte aligned; dwords 4 on its overlay) and its qTDs,
   in one page: the queue head at 0, the qTDs from 128, 64 bytes each */
struct edev;

struct qh {
    struct qh *next;                    /* in its schedule */
    struct edev *dev;                   /* whose (0: a schedule's own) */
    volatile uint32_t *hw;
    uint64_t bus;
    int addr, kind;                     /* endpoint address; 0 control, 2 bulk, 3 interrupt */
    uint8_t *buf;                       /* its bounce buffer (bulk, interrupt) */
    uint64_t buf_bus;
    int buf_size, len;
    int live;                           /* (interrupt) a transfer out */
    int ntd;                            /* the qTDs of the transfer out */
    int tdlen[QTDS];                    /* their lengths; -1: not data (a setup or status stage) */
};

struct edev {
    struct usbdev b;
    struct ehci *e;
    int address, mps0;
    int tt_hub, tt_port;                /* full/low speed: the high-speed hub that translates, its port */
    struct qh *ctl;
    struct qh *ep[32];                  /* by (endpoint number, IN): bulk and interrupt */
};

struct ehci {
    struct usbhc h;
    struct vfiodev *d;
    volatile uint8_t *cap, *op;
    int ports, irq, dead, port_changed;
    uint32_t *frames;                   /* the periodic frame list: 1024 links */
    uint64_t frames_bus;
    struct qh *async_head;              /* the asynchronous ring's head (a queue head never used) */
    struct qh *periodic;                /* the interrupt queue heads, a chain every frame points at */
    struct qh *periodic_end;            /* (an empty queue head ending the chain) */
    uint8_t *ctl_buf;
    uint64_t ctl_bus;
    uint8_t used[128];                  /* device addresses taken */
};

static uint32_t rd(volatile uint8_t *b, int o) { return *(volatile uint32_t *)(b + o); }
static void wr(volatile uint8_t *b, int o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static int wait_reg(volatile uint8_t *b, int o, uint32_t mask, uint32_t want, int ms)
{
    for (int i = 0; i <= ms; i++) {
        if ((rd(b, o) & mask) == want)
            return 0;
        msleep(1);
    }
    return -1;
}

static volatile uint32_t *td(struct qh *q, int i) { return q->hw + (128 + 64 * i) / 4; }
static uint32_t td_bus(struct qh *q, int i) { return (uint32_t)q->bus + (uint32_t)(128 + 64 * i); }

/* ---- queue heads ---- */

/* a queue head for endpoint addr of u (u 0: a schedule's own), kind and
   max packet size mps */
static struct qh *qh_new(struct ehci *e, struct edev *u, int addr, int kind, int mps)
{
    struct qh *q = calloc(1, sizeof *q);
    if (!q)
        return 0;
    if (!(q->hw = vfiodev_dma_alloc(e->d, 4096, 4096, 0, &q->bus)) || q->bus >> 32) {
        if (q->hw)
            vfiodev_dma_free(e->d, (void *)q->hw, 4096);
        free(q);
        return 0;
    }
    q->dev = u;
    q->addr = addr;
    q->kind = kind;
    volatile uint32_t *h = q->hw;
    h[0] = LINK_T;
    h[4] = LINK_T;                      /* the overlay: no qTD next, idle */
    h[5] = LINK_T;
    volatile uint32_t *dummy = td(q, QTD_DUMMY);
    dummy[0] = LINK_T;
    dummy[1] = LINK_T;
    dummy[2] = 0;                       /* (never active) */
    if (!u)
        return q;
    int speed = u->b.speed;             /* 1 full, 2 low, 3 high */
    uint32_t eps = speed == 3 ? 2u : speed == 2 ? 1u : 0u;
    uint32_t c1 = (uint32_t)u->address | (uint32_t)(addr & 15) << 8 | eps << 12 | (uint32_t)mps << 16;
    uint32_t c2 = 1u << 30;             /* one transaction per microframe */
    if (kind == 0)
        c1 |= 1u << 14;                 /* control: the toggle from each qTD */
    if (kind != 3)
        c1 |= 8u << 28;                 /* NAK reloads (asynchronous only) */
    if (speed != 3) {
        if (kind == 0)
            c1 |= 1u << 27;             /* a full/low speed control endpoint */
        c2 |= (uint32_t)u->tt_hub << 16 | (uint32_t)u->tt_port << 23;
    }
    if (kind == 3)                      /* every frame: start in microframe 0 (splits: complete in 2-4) */
        c2 |= speed == 3 ? 0x01u : 0x1C01u;
    h[1] = c1;
    h[2] = c2;
    return q;
}

static void qh_free(struct ehci *e, struct qh *q)
{
    if (!q)
        return;
    if (q->buf)
        vfiodev_dma_free(e->d, q->buf, (size_t)q->buf_size);
    vfiodev_dma_free(e->d, (void *)q->hw, 4096);
    free(q);
}

/* into the asynchronous ring, after its head */
static void async_link(struct ehci *e, struct qh *q)
{
    q->next = e->async_head->next;
    q->hw[0] = e->async_head->hw[0];
    __sync_synchronize();
    e->async_head->next = q;
    e->async_head->hw[0] = (uint32_t)q->bus | LINK_QH;
    __sync_synchronize();
}

/* out of it: unlinked, then the controller told and waited for (the
   doorbell: it no longer holds it), so it may be freed or changed */
static void async_unlink(struct ehci *e, struct qh *q)
{
    struct qh *p = e->async_head;
    while (p->next && p->next != q)
        p = p->next;
    if (p->next != q)
        return;
    p->hw[0] = q->hw[0];
    p->next = q->next;
    __sync_synchronize();
    if (e->dead || !(rd(e->op, USBSTS) & (1u << 15)))      /* the schedule not running */
        return;
    wr(e->op, USBSTS, 1u << 5);
    wr(e->op, USBCMD, rd(e->op, USBCMD) | 1u << 6);        /* interrupt on async advance doorbell */
    if (wait_reg(e->op, USBSTS, 1u << 5, 1u << 5, 100) < 0)
        fprintf(stderr, "ehci: the async advance doorbell went unanswered\n");
    wr(e->op, USBSTS, 1u << 5);
}

/* into the interrupt chain, at its start: every frame points at that */
static void periodic_link(struct ehci *e, struct qh *q)
{
    q->next = e->periodic;
    q->hw[0] = (uint32_t)e->periodic->bus | LINK_QH;
    __sync_synchronize();
    e->periodic = q;
    for (int i = 0; i < 1024; i++)
        e->frames[i] = (uint32_t)q->bus | LINK_QH;
    __sync_synchronize();
}

static void periodic_unlink(struct ehci *e, struct qh *q)
{
    if (e->periodic == q) {
        e->periodic = q->next;
        for (int i = 0; i < 1024; i++)
            e->frames[i] = (uint32_t)e->periodic->bus | LINK_QH;
    } else {
        struct qh *p = e->periodic;
        while (p->next && p->next != q)
            p = p->next;
        if (p->next != q)
            return;
        p->hw[0] = q->hw[0];
        p->next = q->next;
    }
    __sync_synchronize();
    msleep(2);                          /* (a frame or two: the controller is past it) */
}

/* ---- transfers ---- */

/* qTD i of q: pid, len bytes at bus address at, toggle dt; its next (-1:
   none) and where a short packet goes (-1: the dummy, ending the queue) */
static void td_fill(struct qh *q, int i, uint32_t pid, uint64_t at, int len, int dt, int next, int alt, int data)
{
    volatile uint32_t *t = td(q, i);
    t[0] = next < 0 ? LINK_T : td_bus(q, next);
    t[1] = td_bus(q, alt < 0 ? QTD_DUMMY : alt);
    for (int k = 0; k < 5; k++) {
        uint64_t page = (at & ~4095ull) + 4096ull * (uint64_t)k;
        t[3 + k] = (uint32_t)(k ? page : at);
        t[8 + k] = (uint32_t)(page >> 32);
    }
    q->tdlen[i] = data ? len : -1;
    __sync_synchronize();
    t[2] = T_ACTIVE | pid << 8 | 3u << 10 | (next < 0 ? T_IOC : 0) | (uint32_t)len << 16 | (dt ? T_DT : 0);
}

/* the qTDs 0..n-1 queued: the queue head's overlay pointed at the first
   (it is idle: nothing active on it) */
static void td_start(struct qh *q, int n)
{
    q->ntd = n;
    __sync_synchronize();
    q->hw[5] = LINK_T;
    q->hw[4] = td_bus(q, 0);
    __sync_synchronize();
}

/* how the transfer on q stands: 0 still going; 1 done (*moved: its data
   bytes); -1 failed (*stalled: halted by the device) */
static int td_state(struct qh *q, int *moved, int *stalled)
{
    int n = 0;
    *stalled = 0;
    for (int i = 0; i < q->ntd; i++) {
        uint32_t tok = td(q, i)[2];
        if (tok & T_ACTIVE)
            return 0;
        if (tok & T_HALTED) {
            *stalled = !(tok & T_ERRORS);
            return -1;
        }
        int left = (int)(tok >> 16 & 0x7FFF);
        if (left > q->tdlen[i])
            left = q->tdlen[i] > 0 ? q->tdlen[i] : 0;   /* (the controller's count, within the qTD: 0038) */
        if (q->tdlen[i] >= 0) {
            n += q->tdlen[i] - left;
            if (left && (q->kind != 0 || i + 1 >= q->ntd))
                break;                  /* short: the rest never ran (control: the status stage still does) */
        }
    }
    *moved = n;
    return 1;
}

/* a queue head idle again, its qTDs abandoned (it is out of the schedule,
   or halted); the data toggle kept, or reset to DATA0 */
static void qh_reset(struct qh *q, int keep_toggle)
{
    for (int i = 0; i < QTDS; i++)
        td(q, i)[2] = 0;
    q->hw[3] = 0;
    q->hw[4] = LINK_T;
    q->hw[5] = LINK_T;
    q->hw[6] = keep_toggle ? q->hw[6] & T_DT : 0;
    q->ntd = 0;
    __sync_synchronize();
}

/* handle what the controller says, waiting up to ms for something */
static int pump(struct ehci *e, int ms);

/* wait up to ms for the transfer on q (asynchronous): 1 done, -1 failed or timed out */
static int td_wait(struct ehci *e, struct qh *q, int ms, int *moved, int *stalled)
{
    int r = 0, late = 0;                /* (late: looked at once more, whatever kept us) */
    for (long long end = usbhc_ms() + ms; (r = td_state(q, moved, stalled)) == 0 && !late && !e->dead;) {
        late = usbhc_ms() >= end;
        pump(e, late ? 0 : 2);
    }
    if (r == 0) {                       /* timed out: taken off, its qTDs dropped, put back */
        async_unlink(e, q);
        qh_reset(q, 1);
        async_link(e, q);
        return -1;
    }
    if (r < 0)
        qh_reset(q, !*stalled);         /* (a stall: CLEAR_FEATURE(HALT) resets the toggle; else as it was) */
    return r;
}

static int control(struct edev *u, int type, int req, int value, int index, void *data, int len)
{
    struct ehci *e = u->e;
    struct qh *q = u->ctl;
    int in = type & 0x80, moved = 0, stalled;
    if (len < 0 || len > 4096 - 8 || !q || e->dead)
        return -1;
    uint8_t *setup = e->ctl_buf;
    setup[0] = (uint8_t)type;
    setup[1] = (uint8_t)req;
    setup[2] = (uint8_t)value;
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)index;
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)len;
    setup[7] = (uint8_t)(len >> 8);
    if (!in && len)
        memcpy(e->ctl_buf + 64, data, (size_t)len);
    int n = 0;
    td_fill(q, n++, PID_SETUP, e->ctl_bus, 8, 0, 1, -1, 0);
    if (len) {
        td_fill(q, n++, in ? PID_IN : PID_OUT, e->ctl_bus + 64, len, 1, 2, 2, 1);
    }
    td_fill(q, n++, len && in ? PID_OUT : PID_IN, 0, 0, 1, -1, -1, 0);
    td_start(q, n);
    if (td_wait(e, q, 1000, &moved, &stalled) < 0)
        return -1;
    if (in && moved)
        memcpy(data, e->ctl_buf + 64, (size_t)moved);
    return in ? moved : len;
}

static struct qh *ep_of(struct edev *u, int addr)
{
    return u->ep[(addr & 15) * 2 + (addr & 0x80 ? 1 : 0)];
}

static int bulk_open(struct edev *u, const uint8_t *epd, const uint8_t *companion)
{
    (void)companion;
    struct ehci *e = u->e;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if ((epd[3] & 3) != 2 || !mps || !(addr & 15))
        return -1;
    if (ep_of(u, addr))
        return 0;
    struct qh *q = qh_new(e, u, addr, 2, mps);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(e->d, BULK_BUF, BULK_BUF, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        qh_free(e, q);
        return -1;
    }
    q->buf_size = BULK_BUF;
    u->ep[(addr & 15) * 2 + (addr & 0x80 ? 1 : 0)] = q;
    async_link(e, q);
    return 0;
}

static int bulk(struct edev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    struct ehci *e = u->e;
    struct qh *q = ep_of(u, addr);
    int in = addr & 0x80, moved = 0;
    *stalled = 0;
    if (!q || q->kind != 2 || len < 0 || len > BULK_BUF || e->dead)
        return -1;
    if (!in && len)
        memcpy(q->buf, buf, (size_t)len);
    int n = 0, at = 0;
    do {                                /* qTDs of 16 KiB (a 64 KiB-aligned buffer: 4 pages each) */
        int k = len - at < 16384 ? len - at : 16384;
        int last = at + k >= len;
        td_fill(q, n, in ? PID_IN : PID_OUT, q->buf_bus + (uint64_t)at, k, 0, last ? -1 : n + 1, -1, 1);
        n++;
        at += k;
    } while (at < len);
    td_start(q, n);
    if (td_wait(e, q, ms, &moved, stalled) < 0)
        return -1;
    if (in && moved)
        memcpy(buf, q->buf, (size_t)moved);
    return moved;
}

static int clear_halt(struct edev *u, int addr)
{
    struct qh *q = ep_of(u, addr);
    if (!q)
        return -1;
    async_unlink(u->e, q);
    qh_reset(q, 0);                     /* (the device's toggle goes back to DATA0 too) */
    async_link(u->e, q);
    return control(u, 0x02, 1, 0, addr, 0, 0) < 0 ? -1 : 0;     /* CLEAR_FEATURE(ENDPOINT_HALT) */
}

/* an interrupt-IN endpoint's one transfer out */
static void int_arm(struct qh *q)
{
    td_fill(q, 0, PID_IN, q->buf_bus, q->len, 0, -1, -1, 1);
    td_start(q, 1);
    q->live = 1;
}

static int interrupt_in(struct edev *u, const uint8_t *epd)
{
    struct ehci *e = u->e;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if (!(addr & 0x80) || (epd[3] & 3) != 3 || !mps)
        return -1;
    if (ep_of(u, addr))
        return 0;
    struct qh *q = qh_new(e, u, addr, 3, mps);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(e->d, 1024, 1024, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        qh_free(e, q);
        return -1;
    }
    q->buf_size = 1024;
    q->len = mps;
    u->ep[(addr & 15) * 2 + 1] = q;
    int_arm(q);
    periodic_link(e, q);
    return 0;
}

/* interrupt endpoints that delivered: their reports, and armed again */
static void scan_interrupts(struct ehci *e)
{
    for (struct qh *q = e->periodic; q && q != e->periodic_end; q = q->next) {
        if (!q->live)
            continue;
        int moved = 0, stalled, r = td_state(q, &moved, &stalled);
        if (r == 0)
            continue;
        if (r > 0) {
            usbhc_report(&q->dev->b, q->addr, q->buf, moved);
            int_arm(q);
        } else {
            q->live = 0;                /* stalled or gone: the port change says which */
            qh_reset(q, 0);
        }
    }
}

static int u_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return control((struct edev *)u, type, req, value, index, data, len);
}
static int u_interrupt_in(struct usbdev *u, const uint8_t *epd) { return interrupt_in((struct edev *)u, epd); }
static int u_bulk_open(struct usbdev *u, const uint8_t *epd, const uint8_t *companion)
{
    return bulk_open((struct edev *)u, epd, companion);
}
static int u_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    return bulk((struct edev *)u, addr, buf, len, ms, stalled);
}
static int u_clear_halt(struct usbdev *u, int addr) { return clear_halt((struct edev *)u, addr); }
static const struct usbdev_ops dev_ops = { u_control, u_interrupt_in, u_bulk_open, u_bulk, u_clear_halt,
                                           0 /* (a bulk-IN stream: not yet) */, 0, 0, 0, 0, 0, 0 };

/* ---- devices ---- */

static void dev_free(struct usbhc *h, struct usbdev *ud)
{
    struct ehci *e = (struct ehci *)h;
    struct edev *u = (struct edev *)ud;
    usbdev_unlink(ud);
    for (int i = 0; i < 32; i++)
        if (u->ep[i]) {
            if (u->ep[i]->kind == 3)
                periodic_unlink(e, u->ep[i]);
            else
                async_unlink(e, u->ep[i]);
            qh_free(e, u->ep[i]);
        }
    if (u->ctl) {
        async_unlink(e, u->ctl);
        qh_free(e, u->ctl);
    }
    if (u->address)
        e->used[u->address] = 0;
    free(u);
}

/* the device's control queue head, for its address and packet size now */
static int ctl_new(struct ehci *e, struct edev *u)
{
    if (u->ctl) {
        async_unlink(e, u->ctl);
        qh_free(e, u->ctl);
    }
    if (!(u->ctl = qh_new(e, u, 0, 0, u->mps0)))
        return -1;
    async_link(e, u->ctl);
    return 0;
}

static void dev_new(struct usbhc *h, struct usbdev *hubd, int p, int speed)
{
    struct ehci *e = (struct ehci *)h;
    struct edev *hub = (struct edev *)hubd, *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->b.ops = &dev_ops;
    u->e = e;
    usbdev_link(h, &u->b, hubd, p, speed);
    if (hub && speed != 3) {            /* full/low speed: the translator is the nearest high-speed hub's */
        if (hub->b.speed == 3) {
            u->tt_hub = hub->address;
            u->tt_port = p;
        } else {
            u->tt_hub = hub->tt_hub;
            u->tt_port = hub->tt_port;
        }
    }
    u->mps0 = speed == 3 ? 64 : 8;
    int a = 1;
    while (a < 128 && e->used[a])
        a++;
    if (a == 128 || ctl_new(e, u) < 0)
        goto fail;
    if (control(u, 0x80, 6, 0x100, 0, u->b.dev, 8) < 0)
        goto fail;
    if (control(u, 0, 5, a, 0, 0, 0) < 0)       /* SET_ADDRESS */
        goto fail;
    e->used[a] = 1;
    u->address = a;
    msleep(2);                          /* (the device takes its address) */
    if (u->b.dev[7] >= 8)
        u->mps0 = u->b.dev[7];
    if (ctl_new(e, u) < 0)
        goto fail;
    if (usbdev_enumerate(&u->b) == 0)
        return;
fail:
    fprintf(stderr, "ehci: port %d%s: the device did not enumerate\n", p, hub ? " of a hub" : "");
    dev_free(h, &u->b);
}

/* ---- the root hub's ports ---- */

static void scan_ports(struct ehci *e)
{
    e->port_changed = 0;
    for (int p = 1; p <= e->ports; p++) {
        uint32_t v = rd(e->op, PORTSC(p));
        uint32_t keep = v & ~P_CHANGES;         /* (writing the change bits back clears them) */
        if (v & P_CHANGES)
            wr(e->op, PORTSC(p), keep | (v & P_CHANGES));
        if (v & P_OWNER)
            continue;                   /* a companion controller's */
        int there = v & P_CONNECT;
        if (!there && e->h.root[p]) {
            dev_free(&e->h, e->h.root[p]);
            continue;
        }
        if (e->h.root[p] && (v & P_CONNECT_CHANGE)) {
            dev_free(&e->h, e->h.root[p]);      /* (pulled out and in again) */
        } else if (!there || e->h.root[p]) {
            continue;
        }
        if ((v >> 10 & 3) == 1) {       /* line state K: low speed, the companion's */
            wr(e->op, PORTSC(p), keep | P_OWNER);
            continue;
        }
        msleep(100);                    /* (the connection debounced) */
        v = rd(e->op, PORTSC(p));
        if (!(v & P_CONNECT))
            continue;
        keep = v & ~(P_CHANGES | P_ENABLE);
        wr(e->op, PORTSC(p), keep | P_RESET);
        msleep(50);
        wr(e->op, PORTSC(p), keep & ~P_RESET);
        if (wait_reg(e->op, PORTSC(p), P_RESET, 0, 10) < 0)
            continue;
        msleep(2);
        v = rd(e->op, PORTSC(p));
        if (v & P_CHANGES)
            wr(e->op, PORTSC(p), (v & ~P_CHANGES) | (v & P_CHANGES));
        if (!(v & P_ENABLE)) {          /* not high speed: the companion's */
            if (v & P_CONNECT)
                wr(e->op, PORTSC(p), (v & ~P_CHANGES) | P_OWNER);
            continue;
        }
        msleep(10);                     /* reset recovery */
        dev_new(&e->h, 0, p, 3);
    }
}

static int pump(struct ehci *e, int ms)
{
    if (e->dead)
        return -1;
    if (e->irq >= 0) {
        struct pollfd p = { e->irq, POLLIN, 0 };
        if (poll(&p, 1, ms) == 1) {
            uint64_t n;
            if (read(e->irq, &n, 8) != 8)
                return -1;
        }
    } else if (ms > 0) {
        msleep(ms < 2 ? ms : 2);
    }
    uint32_t st = rd(e->op, USBSTS);
    if (st & 0x1F)                      /* (USBINT, error, port change, frame list rollover, host system error) */
        wr(e->op, USBSTS, st & 0x1F);
    if (e->irq >= 0)
        vfiodev_irq_done(e->d, 0);
    if (st & 1u << 4) {
        fprintf(stderr, "ehci: the controller failed (USBSTS %#x)\n", st);
        e->dead = 1;
        return -1;
    }
    if (st & 1u << 2)
        e->port_changed = 1;
    scan_interrupts(e);
    return 0;
}

static int run(struct usbhc *h, int ms)
{
    struct ehci *e = (struct ehci *)h;
    if (e->port_changed)
        scan_ports(e);
    if (pump(e, ms) < 0)
        return -1;
    if (e->port_changed)
        scan_ports(e);
    if (!e->dead)
        usbhc_hubs(h);
    return e->dead ? -1 : 0;
}

static int fd(struct usbhc *h) { return ((struct ehci *)h)->irq; }

static void stop(struct usbhc *h)
{
    struct ehci *e = (struct ehci *)h;
    for (int p = 1; p <= e->ports; p++)
        if (e->h.root[p])
            dev_free(h, e->h.root[p]);
    wr(e->op, USBCMD, 0);
    wait_reg(e->op, USBSTS, 1u << 12, 1u << 12, 100);
    wr(e->op, CONFIGFLAG, 0);           /* (the ports to the companions again) */
    free(e);
}

static const struct usbhc_ops hc_ops = { "EHCI", run, fd, stop, dev_new, dev_free, 0 };

/* take the controller from the firmware (the legacy support capability, in
   configuration space) */
static void bios_handoff(struct ehci *e)
{
    int off = (int)(rd(e->cap, 8) >> 8 & 0xFF);
    for (int n = 0; off >= 0x40 && n < 16; n++) {
        uint32_t v = vfiodev_cfg_read32(e->d, off);
        if ((v & 0xFF) == 1) {
            vfiodev_cfg_write32(e->d, off, v | 1u << 24);
            for (int i = 0; i < 1000 && vfiodev_cfg_read32(e->d, off) & 1u << 16; i++)
                msleep(1);
            vfiodev_cfg_write32(e->d, off + 4, 0);      /* its SMIs off */
            return;
        }
        off = (int)(v >> 8 & 0xFF);
    }
}

struct usbhc *ehci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    const char *w = "";
    struct ehci *e = calloc(1, sizeof *e);
    if (!e)
        return 0;
    e->h.ops = &hc_ops;
    e->h.cb = ops;
    e->d = d;
    e->irq = -1;
    uint64_t size;
    vfiodev_cfg_write32(d, 4, vfiodev_cfg_read32(d, 4) | 2);    /* memory space (bus master: once reset) */
    if (!(e->cap = vfiodev_bar(d, 0, &size)) || size < 0x100) {
        w = "BAR 0";
        goto fail;
    }
    e->op = e->cap + (rd(e->cap, 0) & 0xFF);
    uint32_t hcs = rd(e->cap, 4);
    e->ports = (int)(hcs & 15);
    if (e->ports > MAX_PORTS)
        e->ports = MAX_PORTS;
    bios_handoff(e);
    wr(e->op, USBCMD, rd(e->op, USBCMD) & ~1u);         /* stop, then reset */
    w = "halt";
    if (wait_reg(e->op, USBSTS, 1u << 12, 1u << 12, 100) < 0)
        goto fail;
    wr(e->op, USBCMD, 2);
    w = "reset";
    if (wait_reg(e->op, USBCMD, 2, 0, 1000) < 0)
        goto fail;
    vfiodev_bus_master(d, 1);           /* (reset: no old schedule left to run) */
    w = "DMA memory";
    if (!(e->frames = vfiodev_dma_alloc(d, 4096, 4096, 0, &e->frames_bus)) || e->frames_bus >> 32
        || !(e->ctl_buf = vfiodev_dma_alloc(d, 4096, 4096, 0, &e->ctl_bus)) || e->ctl_bus >> 32
        || !(e->async_head = qh_new(e, 0, 0, 0, 0)) || !(e->periodic_end = qh_new(e, 0, 0, 0, 0)))
        goto fail;
    /* the asynchronous ring: its head alone, pointing at itself */
    e->async_head->hw[0] = (uint32_t)e->async_head->bus | LINK_QH;
    e->async_head->hw[1] = 1u << 15;    /* H: the head of the reclamation list */
    e->async_head->hw[6] = T_HALTED;    /* (never runs anything) */
    e->periodic = e->periodic_end;
    e->periodic_end->hw[6] = T_HALTED;
    for (int i = 0; i < 1024; i++)
        e->frames[i] = (uint32_t)e->periodic_end->bus | LINK_QH;
    if (rd(e->cap, 8) & 1)
        wr(e->op, CTRLDSSEGMENT, 0);    /* (64-bit capable: all of it below 4 GiB) */
    wr(e->op, PERIODICLISTBASE, (uint32_t)e->frames_bus);
    wr(e->op, ASYNCLISTADDR, (uint32_t)e->async_head->bus);
    e->irq = vfiodev_irq(d, 0);         /* (else: polling) */
    wr(e->op, USBINTR, 0x17);           /* USBINT, error, port change, host system error */
    /* run: frame list of 1024, both schedules on, interrupts at most each 1 ms */
    wr(e->op, USBCMD, 8u << 16 | 1u << 5 | 1u << 4 | 1);
    w = "start";
    if (wait_reg(e->op, USBSTS, 1u << 12, 0, 100) < 0)
        goto fail;
    wr(e->op, CONFIGFLAG, 1);           /* every port routed to this controller */
    msleep(5);
    if (hcs & 1u << 4)                  /* port power switched: on */
        for (int p = 1; p <= e->ports; p++)
            wr(e->op, PORTSC(p), (rd(e->op, PORTSC(p)) & ~P_CHANGES) | P_POWER);
    msleep(20);
    e->port_changed = 1;
    return &e->h;
fail:
    if (why)
        *why = w;
    free(e);
    errno = errno ? errno : EIO;
    return 0;
}
