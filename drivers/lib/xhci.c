/* xhci: see xhci.h. The xHCI specification's names (revision 1.2):
   capability, operational and runtime registers, doorbells, rings of
   16-byte TRBs with a cycle bit, device and input contexts. */
#define _GNU_SOURCE
#include "usbhc.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RING_TRBS 256
#define MAX_PORTS USB_ROOT_PORTS

/* TRB types */
enum {
    TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9, TRB_DISABLE_SLOT = 10, TRB_ADDRESS = 11, TRB_CONFIGURE_EP = 12,
    TRB_EVALUATE = 13, TRB_RESET_EP = 14, TRB_STOP_EP = 15, TRB_SET_DEQUEUE = 16, TRB_TRANSFER_EVENT = 32, TRB_COMMAND_DONE = 33, TRB_PORT_CHANGE = 34,
};
#define CC_SUCCESS 1
#define CC_STALL 6
#define CC_SHORT 13
#define BULK_BUF 65536                  /* a bulk transfer's bounce buffer: one TRB's worth */

struct ring {
    volatile uint32_t *trb;
    uint64_t bus;
    int idx, cycle;
};

struct endpoint {
    struct ring ring;
    uint8_t *buf;
    uint64_t buf_bus;
    int buf_size;
    int len, live;                      /* live: always read (interrupt IN, a bulk-IN stream) */
    int nbuf;                           /* (live) transfers queued, each its own len bytes of buf */
    int bulk;                           /* a bulk endpoint: transfers wait for their own event */
    uint64_t want;                      /* (bulk) the TRB whose event ends the transfer */
    int done, code, residual;
};

struct xdev {
    struct usbdev b;
    struct xhci *x;
    int slot, mps0;
    int root_port;
    uint32_t route;                     /* the route string: a hub port per nibble */
    int tt_slot, tt_port;               /* full/low speed behind a high-speed hub: its translator */
    uint8_t *in_ctx, *out_ctx;          /* input and device contexts */
    uint64_t in_bus, out_bus;
    struct endpoint ep[32];             /* by DCI; ep[1] the control endpoint */
    int ctl_done, ctl_code, ctl_residual;
    int max_dci;
};

struct xhci {
    struct usbhc h;
    struct vfiodev *d;
    volatile uint8_t *cap, *op, *rt;
    volatile uint32_t *db;
    int slots, ports, csz, irq;
    uint64_t *dcbaa;
    uint64_t dcbaa_bus;
    struct ring cmd;
    volatile uint32_t *ev;
    uint64_t ev_bus;
    int ev_idx, ev_cycle;
    int cmd_done, cmd_code, cmd_slot;
    struct xdev *by_slot[256];
    int port_changed, dead;
    uint8_t *ctl_buf;
    uint64_t ctl_bus;
};

static uint32_t rd(volatile uint8_t *b, int o) { return *(volatile uint32_t *)(b + o); }
static void wr(volatile uint8_t *b, int o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }
static void wr64(volatile uint8_t *b, int o, uint64_t v)
{
    wr(b, o, (uint32_t)v);
    wr(b, o + 4, (uint32_t)(v >> 32));
}
#define PORTSC(p) (0x400 + 0x10 * ((p) - 1))

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

/* wait up to ms for (reg & mask) == want */
static int wait_reg(volatile uint8_t *b, int o, uint32_t mask, uint32_t want, int ms)
{
    for (int i = 0; i <= ms; i++) {
        if ((rd(b, o) & mask) == want)
            return 0;
        msleep(1);
    }
    return -1;
}

static int ring_new(struct xhci *x, struct ring *r)
{
    r->trb = vfiodev_dma_alloc(x->d, RING_TRBS * 16, 64, 65536, &r->bus);
    if (!r->trb)
        return -1;
    r->idx = 0;
    r->cycle = 1;
    volatile uint32_t *link = r->trb + 4 * (RING_TRBS - 1);
    link[0] = (uint32_t)r->bus;
    link[1] = (uint32_t)(r->bus >> 32);
    link[3] = TRB_LINK << 10 | 2;       /* toggle cycle; the cycle bit is set as we pass */
    return 0;
}

static void ring_free(struct xhci *x, struct ring *r)
{
    if (r->trb)
        vfiodev_dma_free(x->d, (void *)r->trb, RING_TRBS * 16);
    r->trb = 0;
}

/* put a TRB on a ring; its address */
static uint64_t ring_put(struct ring *r, uint64_t param, uint32_t status, uint32_t control)
{
    volatile uint32_t *t = r->trb + 4 * r->idx;
    uint64_t at = r->bus + 16 * (uint64_t)r->idx;
    t[0] = (uint32_t)param;
    t[1] = (uint32_t)(param >> 32);
    t[2] = status;
    __sync_synchronize();
    t[3] = (control & ~1u) | (uint32_t)r->cycle;
    if (++r->idx == RING_TRBS - 1) {
        volatile uint32_t *link = r->trb + 4 * (RING_TRBS - 1);
        __sync_synchronize();
        link[3] = (link[3] & ~1u) | (uint32_t)r->cycle;
        r->idx = 0;
        r->cycle ^= 1;
    }
    return at;
}

static void ring_doorbell(struct xhci *x, int slot, int target)
{
    __sync_synchronize();
    x->db[slot] = (uint32_t)target;
}

/* contexts: 32 or 64 bytes each (HCCPARAMS1.CSZ) */
static volatile uint32_t *in_ctrl(struct xdev *u) { return (volatile uint32_t *)u->in_ctx; }
static volatile uint32_t *in_slot(struct xdev *u) { return (volatile uint32_t *)(u->in_ctx + u->x->csz); }
static volatile uint32_t *in_ep(struct xdev *u, int dci)
{
    return (volatile uint32_t *)(u->in_ctx + u->x->csz * (1 + dci));
}

static void handle_event(struct xhci *x, volatile uint32_t *e)
{
    int type = (int)(e[3] >> 10 & 63), code = (int)(e[2] >> 24), slot = (int)(e[3] >> 24);
    if (type == TRB_COMMAND_DONE) {
        x->cmd_done = 1;
        x->cmd_code = code;
        x->cmd_slot = slot;
    } else if (type == TRB_PORT_CHANGE) {
        x->port_changed = 1;
    } else if (type == TRB_TRANSFER_EVENT) {
        struct xdev *u = x->by_slot[slot];
        int dci = (int)(e[3] >> 16 & 31);
        if (!u)
            return;
        if (dci == 1) {
            u->ctl_done = 1;
            u->ctl_code = code;
            u->ctl_residual = (int)(e[2] & 0xFFFFFF);
            return;
        }
        struct endpoint *p = &u->ep[dci];
        if (p->bulk) {
            uint64_t at = (uint64_t)e[0] | (uint64_t)e[1] << 32;
            if (at == p->want && !p->done) {
                p->done = 1;
                p->code = code;
                p->residual = (int)(e[2] & 0xFFFFFF);
            }
            return;
        }
        if (!p->live)
            return;
        if (code == CC_SUCCESS || code == CC_SHORT) {
            /* which of its buffers: the one the event's TRB points at */
            uint64_t at = (uint64_t)e[0] | (uint64_t)e[1] << 32;
            if (at < p->ring.bus || at >= p->ring.bus + 16 * RING_TRBS || (at & 15))
                return;                 /* (a TRB of the ring, whole: the controller's word is not trusted, 0038) */
            volatile uint32_t *t = p->ring.trb + (at - p->ring.bus) / 4;
            uint64_t b = (uint64_t)t[0] | (uint64_t)t[1] << 32;
            if (b < p->buf_bus || b >= p->buf_bus + (uint64_t)p->nbuf * (uint64_t)p->len ||
                (b - p->buf_bus) % (uint64_t)p->len)
                return;                 /* (the start of one of its buffers: the report stays in it) */
            int got = p->len - (int)(e[2] & 0xFFFFFF);
            usbhc_report(&u->b, (dci - 1) / 2 | 0x80, p->buf + (b - p->buf_bus), got);
            ring_put(&p->ring, b, (uint32_t)p->len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
            ring_doorbell(x, u->slot, dci);
        } else {
            p->live = 0;                /* stalled or gone: the port change says which */
        }
    }
}

/* handle the events there are, waiting up to ms for the first */
static int pump(struct xhci *x, int ms)
{
    if (x->dead)
        return -1;
    volatile uint32_t *e = x->ev + 4 * x->ev_idx;
    if ((int)(e[3] & 1) != x->ev_cycle) {
        if (x->irq >= 0) {
            struct pollfd p = { x->irq, POLLIN, 0 };
            if (poll(&p, 1, ms) == 1) {
                uint64_t n;
                if (read(x->irq, &n, 8) != 8)
                    return -1;
            }
        } else if (ms > 0) {
            msleep(ms < 5 ? ms : 5);
        }
    }
    if (rd(x->op, 0x04) & (1 << 12 | 1 << 2)) {     /* host controller error, host system error */
        fprintf(stderr, "xhci: the controller failed (USBSTS %#x)\n", rd(x->op, 0x04));
        x->dead = 1;
        return -1;
    }
    wr(x->rt, 0x20, 3);                 /* IMAN: interrupt pending cleared, enabled */
    wr(x->op, 0x04, 1 << 3);            /* USBSTS.EINT */
    if (x->irq >= 0)
        vfiodev_irq_done(x->d, 0);
    int n = 0;
    for (;;) {
        e = x->ev + 4 * x->ev_idx;
        if ((int)(e[3] & 1) != x->ev_cycle)
            break;
        __sync_synchronize();
        handle_event(x, e);
        n++;
        if (++x->ev_idx == RING_TRBS) {
            x->ev_idx = 0;
            x->ev_cycle ^= 1;
        }
    }
    if (n)
        wr64(x->rt, 0x38, (x->ev_bus + 16 * (uint64_t)x->ev_idx) | 8);   /* ERDP, EHB cleared */
    return n;
}

/* wait up to ms for *done: 0 (it may still not be: the time is up), or -1 (the controller died) */
static int wait_done(struct xhci *x, const int *done, int ms)
{
    long long end = usbhc_ms() + ms;
    for (int late = 0; !*done && !late;) {
        late = usbhc_ms() >= end;       /* (the events looked at once more, whatever kept us) */
        if (pump(x, late ? 0 : 10) < 0)
            return -1;
    }
    return 0;
}

static int command(struct xhci *x, uint64_t param, uint32_t control)
{
    x->cmd_done = 0;
    ring_put(&x->cmd, param, 0, control);
    ring_doorbell(x, 0, 0);
    if (wait_done(x, &x->cmd_done, 1000) < 0)
        return -1;
    if (!x->cmd_done) {
        fprintf(stderr, "xhci: command %u timed out\n", control >> 10 & 63);
        return -1;
    }
    return x->cmd_code == CC_SUCCESS ? 0 : -1;
}

static int control(struct xdev *u, int type, int req, int value, int index, void *data, int len)
{
    struct xhci *x = u->x;
    struct ring *r = &u->ep[1].ring;
    int in = type & 0x80;
    if (len > 4096 || !r->trb)
        return -1;
    if (!in && len)
        memcpy(x->ctl_buf, data, (size_t)len);
    uint64_t setup = (uint64_t)(type & 0xFF) | (uint64_t)(req & 0xFF) << 8 | (uint64_t)(value & 0xFFFF) << 16
                   | (uint64_t)(index & 0xFFFF) << 32 | (uint64_t)len << 48;
    uint32_t trt = len ? (in ? 3u : 2u) : 0u;
    ring_put(r, setup, 8, TRB_SETUP << 10 | 1 << 6 | trt << 16);
    if (len)
        ring_put(r, x->ctl_bus, (uint32_t)len, TRB_DATA << 10 | (in ? 1u << 16 : 0));
    ring_put(r, 0, 0, TRB_STATUS << 10 | 1 << 5 | (len && in ? 0 : 1u << 16));
    u->ctl_done = 0;
    ring_doorbell(x, u->slot, 1);
    if (wait_done(x, &u->ctl_done, 1000) < 0)
        return -1;
    if (!u->ctl_done || (u->ctl_code != CC_SUCCESS && u->ctl_code != CC_SHORT))
        return -1;
    if (in && len)
        memcpy(data, x->ctl_buf, (size_t)len);
    return len;                         /* (the status stage reports no residue; descriptors carry their length) */
}

/* an endpoint's interval for its context: 125 us units, as a power of two */
static int ep_interval(struct xdev *u, int b_interval)
{
    int v = 0;
    if (u->b.speed >= 3) {                /* high and super speed: 2^(bInterval-1) units already */
        v = b_interval - 1;
    } else {                            /* full and low speed: bInterval in milliseconds */
        for (int units = b_interval * 8; units > 1; units >>= 1)
            v++;
    }
    return v < 3 && u->b.speed < 3 ? 3 : v > 15 ? 15 : v < 0 ? 0 : v;
}

/* add endpoint dci (its ring made) to the device's configuration: its
   context's words 0, 1 and 4 */
static int ep_configure(struct xdev *u, int dci, uint32_t c0, uint32_t c1, uint32_t c4)
{
    struct xhci *x = u->x;
    struct endpoint *p = &u->ep[dci];
    if (dci > u->max_dci)
        u->max_dci = dci;
    memset(u->in_ctx, 0, (size_t)x->csz * 33);
    in_ctrl(u)[1] = 1u << dci | 1;      /* add: the slot and this endpoint */
    if (p->bulk)
        in_ctrl(u)[0] = 1u << dci;      /* (configured already: dropped first, so its toggle starts over) */
    memcpy((void *)in_slot(u), u->out_ctx, (size_t)x->csz);
    in_slot(u)[0] = (in_slot(u)[0] & ~(31u << 27)) | (uint32_t)u->max_dci << 27;
    if (u->b.hub_ports) {                 /* a hub: the controller schedules through it */
        in_slot(u)[0] |= 1u << 26;
        in_slot(u)[1] = (in_slot(u)[1] & 0x00FFFFFFu) | (uint32_t)u->b.hub_ports << 24;
        if (u->b.speed == 3)
            in_slot(u)[2] = (in_slot(u)[2] & ~(3u << 16)) | (uint32_t)u->b.hub_tt << 16;
    }
    volatile uint32_t *c = in_ep(u, dci);
    c[0] = c0;
    c[1] = c1;
    uint64_t next = p->ring.bus + 16 * (uint64_t)p->ring.idx;       /* (a new ring: its start) */
    c[2] = (uint32_t)next | (uint32_t)p->ring.cycle;
    c[3] = (uint32_t)(next >> 32);
    c[4] = c4;
    return command(x, u->in_bus, TRB_CONFIGURE_EP << 10 | (uint32_t)u->slot << 24);
}

static int interrupt_in(struct xdev *u, const uint8_t *epd)
{
    struct xhci *x = u->x;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if (!(addr & 0x80) || (epd[3] & 3) != 3 || !mps)
        return -1;
    int dci = 2 * (addr & 15) + 1;
    struct endpoint *p = &u->ep[dci];
    if (p->live)
        return 0;
    if (!p->ring.trb && ring_new(x, &p->ring) < 0)
        return -1;
    if (!p->buf && !(p->buf = vfiodev_dma_alloc(x->d, 1024, 64, 0, &p->buf_bus)))
        return -1;
    p->buf_size = 1024;
    p->len = mps < 1024 ? mps : 1024;
    p->nbuf = 1;
    /* 3 errors, interrupt IN; average TRB length and max ESIT payload: a packet */
    if (ep_configure(u, dci, (uint32_t)ep_interval(u, epd[6]) << 16, 3u << 1 | 7u << 3 | (uint32_t)mps << 16,
                     (uint32_t)mps | (uint32_t)mps << 16) < 0)
        return -1;
    p->live = 1;
    ring_put(&p->ring, p->buf_bus, (uint32_t)p->len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring_doorbell(x, u->slot, dci);
    return 0;
}

/* a bulk-IN endpoint always read: STREAM_N transfers of len queued, each
   requeued as it is reported (one TRB each: in one DMA block that crosses
   no 64 KiB line) */
#define STREAM_N 8
static int bulk_in_stream(struct xdev *u, const uint8_t *epd, const uint8_t *companion, int len)
{
    struct xhci *x = u->x;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if (!(addr & 0x80) || (epd[3] & 3) != 2 || !mps || !(addr & 15) || len <= 0 || len * STREAM_N > 65536)
        return -1;
    int dci = 2 * (addr & 15) + 1;
    struct endpoint *p = &u->ep[dci];
    if (p->live)
        return 0;
    if (p->bulk || p->buf)
        return -1;                      /* (usbdev_bulk's, or an interrupt endpoint's) */
    if (!p->ring.trb && ring_new(x, &p->ring) < 0)
        return -1;
    if (!(p->buf = vfiodev_dma_alloc(x->d, (size_t)(len * STREAM_N), 64, 65536, &p->buf_bus)))
        return -1;
    p->buf_size = len * STREAM_N;
    p->len = len;
    p->nbuf = STREAM_N;
    int burst = companion && companion[1] == 0x30 && u->b.speed >= 4 ? companion[2] : 0;
    /* 3 errors, bulk IN; average TRB length: a transfer */
    if (ep_configure(u, dci, 0, 3u << 1 | 6u << 3 | (uint32_t)burst << 8 | (uint32_t)mps << 16, (uint32_t)len) < 0)
        return -1;
    p->live = 1;
    for (int i = 0; i < STREAM_N; i++)
        ring_put(&p->ring, p->buf_bus + (uint64_t)(i * len), (uint32_t)len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring_doorbell(x, u->slot, dci);
    return 0;
}

/* ---- bulk endpoints: one transfer at a time, waited for ---- */

static int bulk_dci(struct xdev *u, int addr)
{
    int dci = 2 * (addr & 15) + (addr & 0x80 ? 1 : 0);
    return dci >= 2 && dci < 32 && u->ep[dci].bulk ? dci : -1;
}

static int bulk_open(struct xdev *u, const uint8_t *epd, const uint8_t *companion)
{
    struct xhci *x = u->x;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if ((epd[3] & 3) != 2 || !mps || !(addr & 15))
        return -1;
    int dci = 2 * (addr & 15) + (addr & 0x80 ? 1 : 0);
    struct endpoint *p = &u->ep[dci];
    if (p->bulk)
        return 0;
    if (!p->ring.trb && ring_new(x, &p->ring) < 0)
        return -1;
    if (!p->buf && !(p->buf = vfiodev_dma_alloc(x->d, BULK_BUF, BULK_BUF, 0, &p->buf_bus)))
        return -1;
    p->buf_size = BULK_BUF;
    int burst = companion && companion[1] == 0x30 && u->b.speed >= 4 ? companion[2] : 0;
    uint32_t type = addr & 0x80 ? 6u : 2u;             /* bulk IN, bulk OUT */
    if (ep_configure(u, dci, 0, 3u << 1 | type << 3 | (uint32_t)burst << 8 | (uint32_t)mps << 16, 3072) < 0)
        return -1;
    p->bulk = 1;
    return 0;
}

/* the endpoint's ring after a stall (reset) or a timeout (stopped): the
   controller's dequeue pointer moved to where the next TRB goes */
static int ep_restart(struct xdev *u, int dci, int stalled)
{
    struct xhci *x = u->x;
    struct ring *r = &u->ep[dci].ring;
    uint32_t which = (uint32_t)u->slot << 24 | (uint32_t)dci << 16;
    if (command(x, 0, (stalled ? TRB_RESET_EP : TRB_STOP_EP) << 10 | which) < 0 && stalled)
        return -1;
    return command(x, (r->bus + 16 * (uint64_t)r->idx) | (uint64_t)r->cycle, TRB_SET_DEQUEUE << 10 | which);
}

static int clear_halt(struct xdev *u, int addr)
{
    struct xhci *x = u->x;
    int dci = bulk_dci(u, addr);
    if (dci < 0)
        return -1;
    int r = ep_restart(u, dci, 1);
    if (r < 0) {                        /* not halted (a timeout, say): Reset Endpoint does not take it, yet the
                                           device's toggle goes back to DATA0 below: configured anew */
        volatile uint32_t *o = (volatile uint32_t *)(u->out_ctx + x->csz * dci);
        uint32_t c0 = o[0] & ~7u, c1 = o[1], c4 = o[4];
        command(x, 0, TRB_STOP_EP << 10 | (uint32_t)u->slot << 24 | (uint32_t)dci << 16);
        r = ep_configure(u, dci, c0, c1, c4);
    }
    if (control(u, 0x02, 1, 0, addr, 0, 0) < 0)  /* CLEAR_FEATURE(ENDPOINT_HALT) */
        r = -1;
    return r;
}

static int bulk(struct xdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    struct xhci *x = u->x;
    int dci = bulk_dci(u, addr);
    *stalled = 0;
    if (dci < 0 || len < 0 || len > BULK_BUF || x->dead)
        return -1;
    struct endpoint *p = &u->ep[dci];
    int in = addr & 0x80;
    if (!in && len)
        memcpy(p->buf, buf, (size_t)len);
    p->done = 0;
    p->want = ring_put(&p->ring, p->buf_bus, (uint32_t)len, TRB_NORMAL << 10 | 1 << 5 | (in ? 1 << 2 : 0));
    ring_doorbell(x, u->slot, dci);
    for (long long end = usbhc_ms() + ms, left = ms; !p->done && left >= 0; left = end - usbhc_ms()) {
        if (wait_done(x, &p->done, left < 500 ? (int)left : 500) < 0)
            return -1;
        if (!p->done && !(rd(x->op, PORTSC(u->root_port)) & 1))
            break;                      /* (unplugged: nothing more to wait for) */
    }
    if (!p->done) {
        ep_restart(u, dci, 0);          /* (the TD abandoned) */
        p->want = 0;
        return -1;
    }
    if (p->code == CC_STALL) {
        *stalled = 1;
        return -1;
    }
    if (p->code != CC_SUCCESS && p->code != CC_SHORT)
        return -1;
    int got = len - p->residual;
    if (in && got > 0)
        memcpy(buf, p->buf, (size_t)got);
    return got;
}

static int u_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return control((struct xdev *)u, type, req, value, index, data, len);
}
static int u_interrupt_in(struct usbdev *u, const uint8_t *epd) { return interrupt_in((struct xdev *)u, epd); }
static int u_bulk_open(struct usbdev *u, const uint8_t *epd, const uint8_t *companion)
{
    return bulk_open((struct xdev *)u, epd, companion);
}
static int u_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    return bulk((struct xdev *)u, addr, buf, len, ms, stalled);
}
static int u_clear_halt(struct usbdev *u, int addr) { return clear_halt((struct xdev *)u, addr); }
static int u_bulk_in_stream(struct usbdev *u, const uint8_t *epd, const uint8_t *companion, int len)
{
    return bulk_in_stream((struct xdev *)u, epd, companion, len);
}
static const struct usbdev_ops dev_ops = { u_control, u_interrupt_in, u_bulk_open, u_bulk, u_clear_halt,
                                           u_bulk_in_stream, 0, 0, 0, 0, 0, 0 /* (alternate settings, iso: usbfs only so far) */ };

static void dev_free(struct usbhc *h, struct usbdev *ud)
{
    struct xhci *x = (struct xhci *)h;
    struct xdev *u = (struct xdev *)ud;
    usbdev_unlink(ud);
    if (u->slot) {
        if (!x->dead)
            command(x, 0, TRB_DISABLE_SLOT << 10 | (uint32_t)u->slot << 24);
        x->dcbaa[u->slot] = 0;
        x->by_slot[u->slot] = 0;
    }
    for (int i = 0; i < 32; i++) {
        ring_free(x, &u->ep[i].ring);
        if (u->ep[i].buf)
            vfiodev_dma_free(x->d, u->ep[i].buf, (size_t)u->ep[i].buf_size);
    }
    if (u->in_ctx)
        vfiodev_dma_free(x->d, u->in_ctx, 4096);
    if (u->out_ctx)
        vfiodev_dma_free(x->d, u->out_ctx, 4096);
    free(u);
}

static void dev_attach(struct usbhc *h, struct usbdev *hubd, int p, int speed)
{
    struct xhci *x = (struct xhci *)h;
    struct xdev *hub = (struct xdev *)hubd, *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->b.ops = &dev_ops;
    u->x = x;
    usbdev_link(h, &u->b, hubd, p, speed);
    if (hub) {
        u->root_port = hub->root_port;
        u->route = hub->route | (uint32_t)(p > 15 ? 15 : p) << (4 * hub->b.depth);
        if (speed < 3 && hub->b.speed == 3) {        /* full/low speed under a high-speed hub */
            u->tt_slot = hub->slot;
            u->tt_port = p;
        } else {
            u->tt_slot = hub->tt_slot;
            u->tt_port = hub->tt_port;
        }
    } else {
        u->root_port = p;
    }
    u->in_ctx = vfiodev_dma_alloc(x->d, 4096, 4096, 0, &u->in_bus);
    u->out_ctx = vfiodev_dma_alloc(x->d, 4096, 4096, 0, &u->out_bus);
    if (!u->in_ctx || !u->out_ctx || ring_new(x, &u->ep[1].ring) < 0)
        goto fail;
    if (command(x, 0, TRB_ENABLE_SLOT << 10) < 0 || !x->cmd_slot || x->cmd_slot > x->slots)
        goto fail;
    u->slot = x->cmd_slot;
    x->by_slot[u->slot] = u;
    x->dcbaa[u->slot] = u->out_bus;
    u->mps0 = speed == 4 ? 512 : speed == 3 ? 64 : 8;
    in_ctrl(u)[1] = 3;                  /* add: slot, control endpoint */
    in_slot(u)[0] = u->route | (uint32_t)speed << 20 | 1u << 27;
    in_slot(u)[1] = (uint32_t)u->root_port << 16;
    in_slot(u)[2] = (uint32_t)u->tt_slot | (uint32_t)u->tt_port << 8;
    volatile uint32_t *c = in_ep(u, 1);
    c[1] = 3u << 1 | 4u << 3 | (uint32_t)u->mps0 << 16;
    c[2] = (uint32_t)u->ep[1].ring.bus | 1;
    c[3] = (uint32_t)(u->ep[1].ring.bus >> 32);
    c[4] = 8;
    u->max_dci = 1;
    if (command(x, u->in_bus, TRB_ADDRESS << 10 | (uint32_t)u->slot << 24) < 0) {
        fprintf(stderr, "xhci: port %d: no address (%d)\n", p, x->cmd_code);
        goto fail;
    }
    if (control(u, 0x80, 6, 0x100, 0, u->b.dev, 8) < 0)
        goto fail;
    if (u->b.dev[7] && u->b.dev[7] != u->mps0 && speed < 4) {       /* the real control packet size */
        u->mps0 = u->b.dev[7];
        memset(u->in_ctx, 0, (size_t)x->csz * 3);
        in_ctrl(u)[1] = 2;
        in_ep(u, 1)[1] = 3u << 1 | 4u << 3 | (uint32_t)u->mps0 << 16;
        if (command(x, u->in_bus, TRB_EVALUATE << 10 | (uint32_t)u->slot << 24) < 0)
            goto fail;
    }
    if (usbdev_enumerate(&u->b) == 0)
        return;
fail:
    fprintf(stderr, "xhci: port %d%s: the device did not enumerate\n", p, hub ? " of a hub" : "");
    dev_free(h, &u->b);
}

/* the ports: devices that came and went */
static void scan_ports(struct xhci *x)
{
    x->port_changed = 0;
    for (int p = 1; p <= x->ports; p++) {
        uint32_t v = rd(x->op, PORTSC(p));
        /* RW1C change bits written back clear them; the rest as they are
           (port power kept, port enabled not written) */
        uint32_t keep = v & (1u << 9 | 3u << 14 | 7u << 25);
        if (v & 0x00FE0000)
            wr(x->op, PORTSC(p), keep | (v & 0x00FE0000));
        int there = v & 1;
        if (!there && x->h.root[p]) {
            dev_free(&x->h, x->h.root[p]);
            continue;
        }
        if (!there || x->h.root[p])
            continue;
        if (!(v & 2)) {                 /* not enabled (USB 2): reset the port */
            wr(x->op, PORTSC(p), keep | 1u << 4);
            if (wait_reg(x->op, PORTSC(p), 1u << 21, 1u << 21, 500) < 0)
                continue;
            v = rd(x->op, PORTSC(p));
            wr(x->op, PORTSC(p), keep | (v & 0x00FE0000));
            if (!(v & 2))
                continue;
        }
        dev_attach(&x->h, 0, p, (int)(v >> 10 & 15));
    }
}

static int run(struct usbhc *h, int ms)
{
    struct xhci *x = (struct xhci *)h;
    if (x->port_changed)
        scan_ports(x);
    if (pump(x, ms) < 0)
        return -1;
    if (x->port_changed)
        scan_ports(x);
    if (!x->dead)
        usbhc_hubs(h);
    return x->dead ? -1 : 0;
}

static int fd(struct usbhc *h) { return ((struct xhci *)h)->irq; }

static void stop(struct usbhc *h)
{
    struct xhci *x = (struct xhci *)h;
    for (int p = 1; p <= x->ports; p++)
        if (x->h.root[p])
            dev_free(h, x->h.root[p]);
    wr(x->op, 0, 0);
    wait_reg(x->op, 4, 1, 1, 100);
    free(x);
}

static const struct usbhc_ops hc_ops = { "xHCI", run, fd, stop, dev_attach, dev_free, 0 };

/* take the controller from the firmware (USB legacy support capability) */
static void bios_handoff(struct xhci *x)
{
    uint32_t off = (rd(x->cap, 0x10) >> 16) * 4;
    for (int n = 0; off && n < 64; n++) {
        uint32_t v = rd(x->cap, (int)off);
        if ((v & 0xFF) == 1) {
            wr(x->cap, (int)off, v | 1u << 24);
            wait_reg(x->cap, (int)off, 1u << 16, 0, 1000);
            wr(x->cap, (int)off + 4, rd(x->cap, (int)off + 4) & 0xFFFF0000u);   /* its SMIs off */
            return;
        }
        off = (v >> 8 & 0xFF) ? off + (v >> 8 & 0xFF) * 4 : 0;
    }
}

struct usbhc *xhci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    const char *w = "";
    struct xhci *x = calloc(1, sizeof *x);
    if (!x)
        return 0;
    x->h.ops = &hc_ops;
    x->h.cb = ops;
    x->d = d;
    x->irq = -1;
    uint64_t size;
    vfiodev_cfg_write32(d, 4, vfiodev_cfg_read32(d, 4) | 2);    /* memory space (bus master: once reset) */
    if (!(x->cap = vfiodev_bar(d, 0, &size)) || size < 0x1000) {
        w = "BAR 0";
        goto fail;
    }
    x->op = x->cap + (rd(x->cap, 0) & 0xFF);
    x->rt = x->cap + (rd(x->cap, 0x18) & ~31u);
    x->db = (volatile uint32_t *)(x->cap + (rd(x->cap, 0x14) & ~3u));
    uint32_t hcs1 = rd(x->cap, 4), hcs2 = rd(x->cap, 8);
    x->slots = (int)(hcs1 & 0xFF);
    x->ports = (int)(hcs1 >> 24);
    x->csz = rd(x->cap, 0x10) & 4 ? 64 : 32;
    if (x->ports > MAX_PORTS)
        x->ports = MAX_PORTS;
    bios_handoff(x);
    wr(x->op, 0, rd(x->op, 0) & ~1u);   /* stop, then reset */
    w = "halt";
    if (wait_reg(x->op, 4, 1, 1, 1000) < 0)
        goto fail;
    wr(x->op, 0, 2);
    w = "reset";
    if (wait_reg(x->op, 0, 2, 0, 1000) < 0 || wait_reg(x->op, 4, 1u << 11, 0, 1000) < 0)
        goto fail;
    vfiodev_bus_master(d, 1);           /* (reset: no old schedule left to run) */
    w = "DMA memory";
    if (!(x->dcbaa = vfiodev_dma_alloc(d, 2048, 64, 4096, &x->dcbaa_bus)) || ring_new(x, &x->cmd) < 0
        || !(x->ctl_buf = vfiodev_dma_alloc(d, 4096, 4096, 0, &x->ctl_bus)))
        goto fail;
    int scratch = (int)((hcs2 >> 21 & 31) << 5 | hcs2 >> 27);
    if (scratch) {
        uint64_t abus;
        uint64_t *arr = vfiodev_dma_alloc(d, (size_t)scratch * 8, 64, 4096, &abus);
        if (!arr)
            goto fail;
        for (int i = 0; i < scratch; i++)
            if (!vfiodev_dma_alloc(d, 4096, 4096, 0, &arr[i]))
                goto fail;
        x->dcbaa[0] = abus;
    }
    /* the event ring: one segment */
    uint64_t erst_bus;
    uint64_t *erst = vfiodev_dma_alloc(d, 64, 64, 0, &erst_bus);
    x->ev = vfiodev_dma_alloc(d, RING_TRBS * 16, 64, 65536, &x->ev_bus);
    if (!erst || !x->ev)
        goto fail;
    erst[0] = x->ev_bus;
    erst[1] = RING_TRBS;
    x->ev_cycle = 1;
    wr(x->op, 0x38, (uint32_t)x->slots);                        /* CONFIG: slots enabled */
    wr64(x->op, 0x30, x->dcbaa_bus);
    wr64(x->op, 0x18, x->cmd.bus | 1);                          /* CRCR, cycle 1 */
    wr(x->rt, 0x28, 1);                                         /* ERSTSZ */
    wr64(x->rt, 0x38, x->ev_bus);                               /* ERDP */
    wr64(x->rt, 0x30, erst_bus);                                /* ERSTBA */
    wr(x->rt, 0x24, 4000);                                      /* IMOD: 1 ms */
    wr(x->rt, 0x20, 3);                                         /* IMAN: enabled */
    x->irq = vfiodev_irq(d, 0);                                 /* (else: polling) */
    wr(x->op, 0, 1 | 4);                                        /* run, interrupts on */
    w = "start";
    if (wait_reg(x->op, 4, 1, 0, 1000) < 0)
        goto fail;
    msleep(50);                         /* the ports settle */
    for (int p = 1; p <= x->ports; p++)                          /* port power (where switchable) */
        if (!(rd(x->op, PORTSC(p)) & 1u << 9))
            wr(x->op, PORTSC(p), 1u << 9);
    x->port_changed = 1;
    return &x->h;
fail:
    if (why)
        *why = w;
    free(x);
    errno = errno ? errno : EIO;
    return 0;
}
