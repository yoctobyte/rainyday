/* xhci: see xhci.h. The xHCI specification's names (revision 1.2):
   capability, operational and runtime registers, doorbells, rings of
   16-byte TRBs with a cycle bit, device and input contexts. */
#define _GNU_SOURCE
#include "xhci.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RING_TRBS 256
#define MAX_PORTS 64
#define HUB_PORTS 15                    /* (a hub's ports: at most 15 in a route string's nibble) */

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
    int len, live;
    int bulk;                           /* a bulk endpoint: transfers wait for their own event */
    uint64_t want;                      /* (bulk) the TRB whose event ends the transfer */
    int done, code, residual;
};

struct usbdev {
    struct xhci *x;
    int slot, port, speed, mps0;        /* port: on its hub, or the root hub's */
    struct usbdev *parent;              /* its hub; 0: a root port */
    int root_port, depth;
    uint32_t route;                     /* the route string: a hub port per nibble */
    int tt_slot, tt_port;               /* full/low speed behind a high-speed hub: its translator */
    int hub_ports, hub_dci, hub_tt;     /* a hub: its ports, status-change endpoint, TT think time */
    uint32_t hub_changed;               /* ports its status endpoint reported */
    struct usbdev *child[HUB_PORTS + 1];
    uint8_t *in_ctx, *out_ctx;          /* input and device contexts */
    uint64_t in_bus, out_bus;
    struct endpoint ep[32];             /* by DCI; ep[1] the control endpoint */
    int ctl_done, ctl_code, ctl_residual;
    uint8_t dev[18];
    uint8_t *config;
    int config_len, max_dci;
    void *priv;
};

struct xhci {
    struct vfiodev *d;
    const struct xhci_ops *ops;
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
    struct usbdev *by_slot[256];
    struct usbdev *by_port[MAX_PORTS + 1];
    int port_changed, hub_work, dead;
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
static volatile uint32_t *in_ctrl(struct usbdev *u) { return (volatile uint32_t *)u->in_ctx; }
static volatile uint32_t *in_slot(struct usbdev *u) { return (volatile uint32_t *)(u->in_ctx + u->x->csz); }
static volatile uint32_t *in_ep(struct usbdev *u, int dci)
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
        struct usbdev *u = x->by_slot[slot];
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
            int got = p->len - (int)(e[2] & 0xFFFFFF);
            if (u->hub_ports && dci == u->hub_dci) {        /* a hub: which ports changed */
                for (int i = 0; i < got && i < 4; i++)
                    u->hub_changed |= (uint32_t)p->buf[i] << (8 * i);
                x->hub_work = 1;
            } else if (x->ops->report && got > 0)
                x->ops->report(x, u, dci, p->buf, got);
            ring_put(&p->ring, p->buf_bus, (uint32_t)p->len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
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

static int command(struct xhci *x, uint64_t param, uint32_t control)
{
    x->cmd_done = 0;
    ring_put(&x->cmd, param, 0, control);
    ring_doorbell(x, 0, 0);
    for (int t = 0; t < 1000 && !x->cmd_done; t += 10)
        if (pump(x, 10) < 0)
            return -1;
    if (!x->cmd_done) {
        fprintf(stderr, "xhci: command %u timed out\n", control >> 10 & 63);
        return -1;
    }
    return x->cmd_code == CC_SUCCESS ? 0 : -1;
}

int usbdev_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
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
    for (int t = 0; t < 1000 && !u->ctl_done; t += 10)
        if (pump(x, 10) < 0)
            return -1;
    if (!u->ctl_done || (u->ctl_code != CC_SUCCESS && u->ctl_code != CC_SHORT))
        return -1;
    if (in && len)
        memcpy(data, x->ctl_buf, (size_t)len);
    return len;                         /* (the status stage reports no residue; descriptors carry their length) */
}

int usbdev_string(struct usbdev *u, int index, char *out, int n)
{
    uint8_t b[255];
    out[0] = 0;
    if (!index || n < 1)
        return -1;
    memset(b, 0, sizeof b);
    if (usbdev_control(u, 0x80, 6, 0x300 | index, 0x0409, b, 255) < 0 || b[1] != 3)
        return -1;
    int k = 0;
    for (int i = 2; i + 1 < b[0] && k < n - 1; i += 2)
        out[k++] = b[i + 1] || b[i] < 32 || b[i] > 126 ? '?' : (char)b[i];
    out[k] = 0;
    return k;
}

const uint8_t *usbdev_device_desc(struct usbdev *u) { return u->dev; }
const uint8_t *usbdev_config_desc(struct usbdev *u, int *len)
{
    *len = u->config_len;
    return u->config;
}
int usbdev_port(struct usbdev *u) { return u->port; }
void usbdev_set_priv(struct usbdev *u, void *p) { u->priv = p; }
void *usbdev_priv(struct usbdev *u) { return u->priv; }

/* an endpoint's interval for its context: 125 us units, as a power of two */
static int ep_interval(struct usbdev *u, int b_interval)
{
    int v = 0;
    if (u->speed >= 3) {                /* high and super speed: 2^(bInterval-1) units already */
        v = b_interval - 1;
    } else {                            /* full and low speed: bInterval in milliseconds */
        for (int units = b_interval * 8; units > 1; units >>= 1)
            v++;
    }
    return v < 3 && u->speed < 3 ? 3 : v > 15 ? 15 : v < 0 ? 0 : v;
}

/* add endpoint dci (its ring made) to the device's configuration: its
   context's words 0, 1 and 4 */
static int ep_configure(struct usbdev *u, int dci, uint32_t c0, uint32_t c1, uint32_t c4)
{
    struct xhci *x = u->x;
    struct endpoint *p = &u->ep[dci];
    if (dci > u->max_dci)
        u->max_dci = dci;
    memset(u->in_ctx, 0, (size_t)x->csz * 33);
    in_ctrl(u)[1] = 1u << dci | 1;      /* add: the slot and this endpoint */
    memcpy((void *)in_slot(u), u->out_ctx, (size_t)x->csz);
    in_slot(u)[0] = (in_slot(u)[0] & ~(31u << 27)) | (uint32_t)u->max_dci << 27;
    if (u->hub_ports) {                 /* a hub: the controller schedules through it */
        in_slot(u)[0] |= 1u << 26;
        in_slot(u)[1] = (in_slot(u)[1] & 0x00FFFFFFu) | (uint32_t)u->hub_ports << 24;
        if (u->speed == 3)
            in_slot(u)[2] = (in_slot(u)[2] & ~(3u << 16)) | (uint32_t)u->hub_tt << 16;
    }
    volatile uint32_t *c = in_ep(u, dci);
    c[0] = c0;
    c[1] = c1;
    c[2] = (uint32_t)p->ring.bus | 1;
    c[3] = (uint32_t)(p->ring.bus >> 32);
    c[4] = c4;
    return command(x, u->in_bus, TRB_CONFIGURE_EP << 10 | (uint32_t)u->slot << 24);
}

int usbdev_interrupt_in(struct usbdev *u, const uint8_t *epd)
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
    /* 3 errors, interrupt IN; average TRB length and max ESIT payload: a packet */
    if (ep_configure(u, dci, (uint32_t)ep_interval(u, epd[6]) << 16, 3u << 1 | 7u << 3 | (uint32_t)mps << 16,
                     (uint32_t)mps | (uint32_t)mps << 16) < 0)
        return -1;
    p->live = 1;
    ring_put(&p->ring, p->buf_bus, (uint32_t)p->len, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring_doorbell(x, u->slot, dci);
    return 0;
}

/* ---- bulk endpoints: one transfer at a time, waited for ---- */

static int bulk_dci(struct usbdev *u, int addr)
{
    int dci = 2 * (addr & 15) + (addr & 0x80 ? 1 : 0);
    return dci >= 2 && dci < 32 && u->ep[dci].bulk ? dci : -1;
}

int usbdev_bulk_open(struct usbdev *u, const uint8_t *epd, const uint8_t *companion)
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
    int burst = companion && companion[1] == 0x30 && u->speed >= 4 ? companion[2] : 0;
    uint32_t type = addr & 0x80 ? 6u : 2u;             /* bulk IN, bulk OUT */
    if (ep_configure(u, dci, 0, 3u << 1 | type << 3 | (uint32_t)burst << 8 | (uint32_t)mps << 16, 3072) < 0)
        return -1;
    p->bulk = 1;
    return 0;
}

/* the endpoint's ring after a stall (reset) or a timeout (stopped): the
   controller's dequeue pointer moved to where the next TRB goes */
static int ep_restart(struct usbdev *u, int dci, int stalled)
{
    struct xhci *x = u->x;
    struct ring *r = &u->ep[dci].ring;
    uint32_t which = (uint32_t)u->slot << 24 | (uint32_t)dci << 16;
    if (command(x, 0, (stalled ? TRB_RESET_EP : TRB_STOP_EP) << 10 | which) < 0 && stalled)
        return -1;
    return command(x, (r->bus + 16 * (uint64_t)r->idx) | (uint64_t)r->cycle, TRB_SET_DEQUEUE << 10 | which);
}

int usbdev_clear_halt(struct usbdev *u, int addr)
{
    int dci = bulk_dci(u, addr);
    if (dci < 0)
        return -1;
    int r = ep_restart(u, dci, 1);
    if (usbdev_control(u, 0x02, 1, 0, addr, 0, 0) < 0)  /* CLEAR_FEATURE(ENDPOINT_HALT) */
        r = -1;
    return r;
}

int usbdev_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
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
    for (int t = 0; t < ms && !p->done; t += 10)
        if (pump(x, 10) < 0)
            return -1;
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

int usbdev_speed(struct usbdev *u) { return u->speed; }

static void dev_free(struct xhci *x, struct usbdev *u)
{
    if (!u)
        return;
    for (int i = 1; i <= HUB_PORTS; i++)        /* a hub's devices go first */
        if (u->child[i])
            dev_free(x, u->child[i]);
    if (x->ops->detach && !u->hub_ports)
        x->ops->detach(x, u);
    if (u->slot) {
        if (!x->dead)
            command(x, 0, TRB_DISABLE_SLOT << 10 | (uint32_t)u->slot << 24);
        x->dcbaa[u->slot] = 0;
        x->by_slot[u->slot] = 0;
    }
    if (u->parent)
        u->parent->child[u->port] = 0;
    else
        x->by_port[u->port] = 0;
    for (int i = 0; i < 32; i++) {
        ring_free(x, &u->ep[i].ring);
        if (u->ep[i].buf)
            vfiodev_dma_free(x->d, u->ep[i].buf, (size_t)u->ep[i].buf_size);
    }
    if (u->in_ctx)
        vfiodev_dma_free(x->d, u->in_ctx, 4096);
    if (u->out_ctx)
        vfiodev_dma_free(x->d, u->out_ctx, 4096);
    free(u->config);
    free(u);
}

/* a device on port p, enabled: its slot, address, descriptors, configuration */
static void hub_setup(struct xhci *x, struct usbdev *u);

/* a device on port p of hub (0: the root hub), enabled: its slot, address,
   descriptors, configuration */
static void dev_attach(struct xhci *x, struct usbdev *hub, int p, int speed)
{
    struct usbdev *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->x = x;
    u->port = p;
    u->speed = speed;
    u->parent = hub;
    if (hub) {
        hub->child[p] = u;
        u->root_port = hub->root_port;
        u->depth = hub->depth + 1;
        u->route = hub->route | (uint32_t)(p > 15 ? 15 : p) << (4 * hub->depth);
        if (speed < 3 && hub->speed == 3) {        /* full/low speed under a high-speed hub */
            u->tt_slot = hub->slot;
            u->tt_port = p;
        } else {
            u->tt_slot = hub->tt_slot;
            u->tt_port = hub->tt_port;
        }
    } else {
        x->by_port[p] = u;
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
    if (usbdev_control(u, 0x80, 6, 0x100, 0, u->dev, 8) < 0)
        goto fail;
    if (u->dev[7] && u->dev[7] != u->mps0 && speed < 4) {       /* the real control packet size */
        u->mps0 = u->dev[7];
        memset(u->in_ctx, 0, (size_t)x->csz * 3);
        in_ctrl(u)[1] = 2;
        in_ep(u, 1)[1] = 3u << 1 | 4u << 3 | (uint32_t)u->mps0 << 16;
        if (command(x, u->in_bus, TRB_EVALUATE << 10 | (uint32_t)u->slot << 24) < 0)
            goto fail;
    }
    uint8_t head[9];
    if (usbdev_control(u, 0x80, 6, 0x100, 0, u->dev, 18) < 0 || usbdev_control(u, 0x80, 6, 0x200, 0, head, 9) < 0)
        goto fail;
    u->config_len = head[2] | head[3] << 8;
    if (u->config_len < 9 || u->config_len > 4096 || !(u->config = malloc((size_t)u->config_len)))
        goto fail;
    if (usbdev_control(u, 0x80, 6, 0x200, 0, u->config, u->config_len) < 0)
        goto fail;
    if (usbdev_control(u, 0, 9, u->config[5], 0, 0, 0) < 0)     /* SET_CONFIGURATION */
        goto fail;
    if (u->dev[4] == 9) {               /* a hub */
        hub_setup(x, u);
        return;
    }
    if (x->ops->attach)
        x->ops->attach(x, u);
    return;
fail:
    fprintf(stderr, "xhci: port %d%s: the device did not enumerate\n", p, hub ? " of a hub" : "");
    dev_free(x, u);
}

/* ---- hubs (USB 2.0 chapter 11): class requests on its ports ---- */

enum { PORT_CONNECTION = 0, PORT_ENABLE = 1, PORT_RESET = 4, PORT_POWER = 8,
       C_PORT_CONNECTION = 16, C_PORT_ENABLE = 17, C_PORT_SUSPEND = 18, C_PORT_OVER_CURRENT = 19,
       C_PORT_RESET = 20 };

static int hub_port_status(struct usbdev *h, int port, uint16_t *status, uint16_t *change)
{
    uint8_t b[4];
    if (usbdev_control(h, 0xA3, 0, 0, port, b, 4) < 0)     /* GET_STATUS, port */
        return -1;
    *status = (uint16_t)(b[0] | b[1] << 8);
    *change = (uint16_t)(b[2] | b[3] << 8);
    return 0;
}

static void hub_feature(struct usbdev *h, int set, int feature, int port)
{
    usbdev_control(h, 0x23, set ? 3 : 1, feature, port, 0, 0);   /* SET_/CLEAR_FEATURE, port */
}

/* a hub port that changed: its device gone, or a new one reset and attached */
static void hub_port(struct xhci *x, struct usbdev *h, int port)
{
    uint16_t st, ch;
    if (hub_port_status(h, port, &st, &ch) < 0)
        return;
    for (int f = 0; f < 5; f++)
        if (ch & (1 << f))
            hub_feature(h, 0, C_PORT_CONNECTION + f, port);
    if (!(st & 1)) {
        if (h->child[port])
            dev_free(x, h->child[port]);
        return;
    }
    if (h->child[port] && !(ch & 1))
        return;                         /* (the same device) */
    if (h->child[port])
        dev_free(x, h->child[port]);    /* (a new one in its place) */
    if (h->depth >= 4)
        return;                         /* (five hubs deep: as far as a route string goes) */
    hub_feature(h, 1, PORT_RESET, port);
    for (int i = 0; i < 50; i++) {
        msleep(10);
        if (hub_port_status(h, port, &st, &ch) < 0)
            return;
        if (ch & (1 << (C_PORT_RESET - 16)))
            break;
    }
    hub_feature(h, 0, C_PORT_RESET, port);
    if (!(st & 1) || !(st & 2))
        return;                         /* gone, or not enabled */
    msleep(10);                         /* reset recovery */
    int speed = st & (1 << 9) ? 2 : st & (1 << 10) ? 3 : 1;      /* low, high, else full */
    dev_attach(x, h, port, speed);
}

/* a hub enumerated: its descriptor, its status endpoint, its ports powered */
static void hub_setup(struct xhci *x, struct usbdev *u)
{
    uint8_t d[16];
    memset(d, 0, sizeof d);
    if (usbdev_control(u, 0xA0, 6, 0x2900, 0, d, 9) < 0 || d[1] != 0x29) {     /* hub descriptor */
        fprintf(stderr, "xhci: port %d: a hub without its descriptor\n", u->port);
        return;
    }
    u->hub_ports = d[2] > HUB_PORTS ? HUB_PORTS : d[2];
    u->hub_tt = (d[3] >> 5) & 3;
    const uint8_t *c = u->config;
    for (int at = 0; at + 2 <= u->config_len && c[at] >= 2; at += c[at])
        if (c[at + 1] == 5 && (c[at + 2] & 0x80) && (c[at + 3] & 3) == 3) {
            u->hub_dci = 2 * (c[at + 2] & 15) + 1;
            if (usbdev_interrupt_in(u, c + at) < 0) {
                fprintf(stderr, "xhci: port %d: the hub's status endpoint\n", u->port);
                return;
            }
            break;
        }
    for (int p = 1; p <= u->hub_ports; p++)
        hub_feature(u, 1, PORT_POWER, p);
    msleep(2 * d[5] + 20);              /* power on to power good */
    u->hub_changed = ~0u;               /* look at every port once */
    x->hub_work = 1;
}

/* the hubs whose ports changed, all the way down */
static void scan_hubs(struct xhci *x, struct usbdev *u)
{
    if (!u || !u->hub_ports)
        return;
    uint32_t bits = u->hub_changed;
    u->hub_changed = 0;
    for (int p = 1; p <= u->hub_ports; p++)
        if (bits & (1u << p))
            hub_port(x, u, p);
    for (int p = 1; p <= u->hub_ports; p++)
        scan_hubs(x, u->child[p]);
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
        if (!there && x->by_port[p]) {
            dev_free(x, x->by_port[p]);
            continue;
        }
        if (!there || x->by_port[p])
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
        dev_attach(x, 0, p, (int)(v >> 10 & 15));
    }
}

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

struct xhci *xhci_open(struct vfiodev *d, const struct xhci_ops *ops, const char **why)
{
    const char *w = "";
    struct xhci *x = calloc(1, sizeof *x);
    if (!x)
        return 0;
    x->d = d;
    x->ops = ops;
    x->irq = -1;
    uint64_t size;
    vfiodev_cfg_write32(d, 4, vfiodev_cfg_read32(d, 4) | 6);    /* memory space, bus master */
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
    return x;
fail:
    if (why)
        *why = w;
    free(x);
    errno = errno ? errno : EIO;
    return 0;
}

int xhci_run(struct xhci *x, int ms)
{
    if (x->port_changed)
        scan_ports(x);
    if (pump(x, ms) < 0)
        return -1;
    if (x->port_changed)
        scan_ports(x);
    while (x->hub_work && !x->dead) {
        x->hub_work = 0;
        for (int p = 1; p <= x->ports; p++)
            scan_hubs(x, x->by_port[p]);
    }
    return 0;
}

int xhci_fd(struct xhci *x) { return x->irq; }

void xhci_stop(struct xhci *x)
{
    for (int p = 1; p <= x->ports; p++)
        if (x->by_port[p])
            dev_free(x, x->by_port[p]);
    wr(x->op, 0, 0);
    wait_reg(x->op, 4, 1, 1, 100);
    free(x);
}
