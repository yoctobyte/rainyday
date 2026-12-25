/* uhci: a USB 1.1 host controller (UHCI, Intel's design guide revision
   1.1) for usb.c: full and low speed devices, on its I/O ports (BAR 4,
   through the device gate's reads and writes). The specification's names:
   a frame list of 1024 links, queue heads (QHs) and transfer descriptors
   (TDs), one TD per packet. Every frame reaches one chain of queue heads:
   the interrupt endpoints' and then the control and bulk ones'. The
   controller has no port change interrupt: the ports are looked at each
   time it runs. As the companion of an EHCI it drives what the EHCI hands
   over (the full and low speed devices on its ports). */
#define _GNU_SOURCE
#include "usbhc.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_PORTS 8
#define BULK_BUF 65536

/* I/O registers */
enum { USBCMD = 0x00, USBSTS = 0x02, USBINTR = 0x04, FRNUM = 0x06, FRBASEADD = 0x08, SOFMOD = 0x0C,
       PORTSC1 = 0x10 };
#define PORTSC(p) (PORTSC1 + 2 * ((p) - 1))
#define LEGSUP 0xC0                     /* (configuration space) legacy support */
/* PORTSC */
#define P_CONNECT 0x0001u
#define P_CONNECT_CHANGE 0x0002u
#define P_ENABLE 0x0004u
#define P_ENABLE_CHANGE 0x0008u
#define P_RESUME 0x0040u
#define P_ALWAYS 0x0080u                /* (reads 1 on a port that is there) */
#define P_LOW_SPEED 0x0100u
#define P_RESET 0x0200u
#define P_SUSPEND 0x1000u
#define P_KEEP (P_ENABLE | P_RESUME | P_RESET | P_SUSPEND)     /* (the rest: read only, or written 1 to clear) */
/* TD control and status */
#define S_ACTIVE (1u << 23)
#define S_STALLED (1u << 22)
#define S_ERRORS (0x76u << 16)          /* stalled, buffer, babble, CRC/timeout, bitstuff (not NAK) */
#define S_FAULTS (0x36u << 16)          /* (the same but stalled: the bus's, not the device's) */
#define S_IOC (1u << 24)
#define S_LS (1u << 26)
#define S_SPD (1u << 29)                /* short packet: the queue stops there */
#define PID_SETUP 0x2Du
#define PID_IN 0x69u
#define PID_OUT 0xE1u
#define LINK_T 1u
#define LINK_QH 2u
#define LINK_VF 4u                      /* (a TD's link) depth first: the next packet in the same frame */

/* a queue head and its TDs, in one block of DMA memory: the queue head
   (8 bytes) at 0, the TDs from 16, 16 bytes each */
struct qh {
    struct qh *next;
    struct udev *dev;                   /* whose (0: the schedule's own) */
    volatile uint32_t *hw;
    uint64_t bus;
    size_t size;
    int ntd_max;
    int addr, kind, mps;                /* endpoint address; 0 control, 2 bulk, 3 interrupt */
    int toggle;                         /* the next data packet's (bulk, interrupt) */
    uint8_t *buf;
    uint64_t buf_bus;
    int buf_size, len;
    int ntd, live;
};

struct udev {
    struct usbdev b;
    struct uhci *c;
    int address, mps0;
    struct qh *ctl;
    struct qh *ep[32];
};

struct uhci {
    struct usbhc h;
    struct vfiodev *d;
    int bar, ports, irq, dead;
    uint32_t *frames;
    uint64_t frames_bus;
    struct qh *skel;                    /* the chain's head (every frame points at it); empty */
    uint8_t *ctl_buf;
    uint64_t ctl_bus;
    uint8_t used[128];
};

static uint16_t rd16(struct uhci *c, int o) { return (uint16_t)vfiodev_io_read(c->d, c->bar, o, 2); }
static void wr16(struct uhci *c, int o, uint16_t v) { vfiodev_io_write(c->d, c->bar, o, 2, v); }
static void wr32(struct uhci *c, int o, uint32_t v) { vfiodev_io_write(c->d, c->bar, o, 4, v); }

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static volatile uint32_t *td(struct qh *q, int i) { return q->hw + (16 + 16 * i) / 4; }
static uint32_t td_bus(struct qh *q, int i) { return (uint32_t)q->bus + (uint32_t)(16 + 16 * i); }

/* ---- queue heads ---- */

static struct qh *qh_new(struct uhci *c, struct udev *u, int addr, int kind, int mps, int ntd)
{
    struct qh *q = calloc(1, sizeof *q);
    if (!q)
        return 0;
    q->size = (size_t)(16 + 16 * ntd + 4095) & ~(size_t)4095;
    if (!(q->hw = vfiodev_dma_alloc(c->d, q->size, 4096, 0, &q->bus)) || q->bus >> 32) {
        if (q->hw)
            vfiodev_dma_free(c->d, (void *)q->hw, q->size);
        free(q);
        return 0;
    }
    q->dev = u;
    q->ntd_max = ntd;
    q->addr = addr;
    q->kind = kind;
    q->mps = mps;
    q->hw[0] = LINK_T;
    q->hw[1] = LINK_T;                  /* (no TDs: idle) */
    return q;
}

static void qh_free(struct uhci *c, struct qh *q)
{
    if (!q)
        return;
    if (q->buf)
        vfiodev_dma_free(c->d, q->buf, (size_t)q->buf_size);
    vfiodev_dma_free(c->d, (void *)q->hw, q->size);
    free(q);
}

/* into the chain: interrupt queue heads first (after the skeleton), the
   rest at the end */
static void qh_link(struct uhci *c, struct qh *q)
{
    struct qh *p = c->skel;
    if (q->kind != 3)
        while (p->next)
            p = p->next;
    q->next = p->next;
    q->hw[0] = p->hw[0];
    __sync_synchronize();
    p->next = q;
    p->hw[0] = (uint32_t)q->bus | LINK_QH;
    __sync_synchronize();
}

/* out of it; a frame or two later the controller is past it */
static void qh_unlink(struct uhci *c, struct qh *q)
{
    struct qh *p = c->skel;
    while (p->next && p->next != q)
        p = p->next;
    if (p->next != q)
        return;
    p->hw[0] = q->hw[0];
    p->next = q->next;
    __sync_synchronize();
    if (!c->dead)
        msleep(2);
}

/* ---- transfers ---- */

static uint32_t td_status(struct udev *u, int last)
{
    return S_ACTIVE | 3u << 27 | (u->b.speed == 2 ? S_LS : 0) | (last ? S_IOC : 0);
}

/* TD i: one packet, pid, len bytes at bus address at, toggle dt */
static void td_fill(struct qh *q, int i, uint32_t pid, uint64_t at, int len, int dt, int last, int spd)
{
    struct udev *u = q->dev;
    volatile uint32_t *t = td(q, i);
    t[0] = last ? LINK_T : td_bus(q, i + 1) | LINK_VF;
    t[2] = pid | (uint32_t)u->address << 8 | (uint32_t)(q->addr & 15) << 15 | (uint32_t)(dt & 1) << 19
         | (uint32_t)((len - 1) & 0x7FF) << 21;
    t[3] = (uint32_t)at;
    __sync_synchronize();
    t[1] = td_status(u, last) | (spd ? S_SPD : 0);
}

static void td_start(struct qh *q, int n)
{
    q->ntd = n;
    __sync_synchronize();
    q->hw[1] = td_bus(q, 0);
    __sync_synchronize();
}

/* how the transfer on q stands: 0 going; 1 done (*moved: the data bytes,
   *packets: the data packets that went); -1 failed (*stalled) */
static int td_state(struct qh *q, int first_data, int ndata, int *moved, int *packets, int *stalled)
{
    int n = 0, k = 0;
    *stalled = 0;
    for (int i = 0; i < q->ntd; i++) {
        uint32_t st = td(q, i)[1];
        if (st & S_ACTIVE) {
            if (q->hw[1] & LINK_T)      /* (the queue stopped: a short packet before it) */
                break;
            return 0;
        }
        if (st & S_ERRORS) {
            *stalled = !(st & S_FAULTS);
            return -1;
        }
        if (i >= first_data && i < first_data + ndata) {
            int got = (int)((st + 1) & 0x7FF);
            int want = (int)(((td(q, i)[2] >> 21) + 1) & 0x7FF);
            if (got > want)
                got = want;             /* (the controller's count, not past what the TD asked: 0038) */
            n += got;
            k++;
            if (got < want) {           /* short: the data stage over */
                if (q->kind == 0 && first_data + ndata < q->ntd) {
                    /* control: on to the status stage (queued again by hand) */
                    int s = first_data + ndata;
                    if (td(q, s)[1] & S_ACTIVE) {
                        q->hw[1] = td_bus(q, s);
                        __sync_synchronize();
                        return 0;
                    }
                    continue;
                }
                break;
            }
        }
    }
    *moved = n;
    *packets = k;
    return 1;
}

static void qh_idle(struct qh *q)
{
    q->hw[1] = LINK_T;
    __sync_synchronize();
    for (int i = 0; i < q->ntd; i++)
        td(q, i)[1] = 0;
    q->ntd = 0;
}

static int pump(struct uhci *c, int ms);

/* wait up to ms for the transfer on q: 1 done, -1 failed or timed out */
static int td_wait(struct uhci *c, struct qh *q, int first_data, int ndata, int ms, int *moved, int *packets,
                   int *stalled)
{
    int r = 0, late = 0;                /* (late: looked at once more, whatever kept us) */
    for (long long end = usbhc_ms() + ms; (r = td_state(q, first_data, ndata, moved, packets, stalled)) == 0 && !late && !c->dead;) {
        late = usbhc_ms() >= end;
        pump(c, late ? 0 : 2);
    }
    if (r == 0) {                       /* timed out: the TDs taken off (the controller past them next frame) */
        q->hw[1] = LINK_T;
        __sync_synchronize();
        msleep(2);
        *packets = 0;                   /* (the packets that went: the toggle moves on by them) */
        for (int i = first_data; i < first_data + ndata && !(td(q, i)[1] & (S_ACTIVE | S_ERRORS)); i++)
            ++*packets;
        qh_idle(q);
        return -1;
    }
    qh_idle(q);
    return r;
}

static int control(struct udev *u, int type, int req, int value, int index, void *data, int len)
{
    struct uhci *c = u->c;
    struct qh *q = u->ctl;
    int in = type & 0x80, moved = 0, packets, stalled;
    int mps = u->mps0;
    if (len < 0 || len > 4096 - 8 || !q || c->dead || (len + mps - 1) / mps + 2 > q->ntd_max)
        return -1;
    uint8_t *setup = c->ctl_buf;
    setup[0] = (uint8_t)type;
    setup[1] = (uint8_t)req;
    setup[2] = (uint8_t)value;
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)index;
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)len;
    setup[7] = (uint8_t)(len >> 8);
    if (!in && len)
        memcpy(c->ctl_buf + 64, data, (size_t)len);
    int n = 0;
    td_fill(q, n++, PID_SETUP, c->ctl_bus, 8, 0, 0, 0);
    int dt = 1;
    for (int at = 0; at < len; at += mps, dt ^= 1) {
        int k = len - at < mps ? len - at : mps;
        td_fill(q, n++, in ? PID_IN : PID_OUT, c->ctl_bus + 64 + (uint64_t)at, k, dt, 0, in);
    }
    int ndata = n - 1;
    td_fill(q, n++, len && in ? PID_OUT : PID_IN, 0, 0, 1, 1, 0);
    td_start(q, n);
    if (td_wait(c, q, 1, ndata, 1000, &moved, &packets, &stalled) < 0)
        return -1;
    if (in && moved)
        memcpy(data, c->ctl_buf + 64, (size_t)moved);
    return in ? moved : len;
}

static struct qh **ep_slot(struct udev *u, int addr) { return &u->ep[(addr & 15) * 2 + (addr & 0x80 ? 1 : 0)]; }

static int bulk_open(struct udev *u, const uint8_t *epd, const uint8_t *companion)
{
    (void)companion;
    struct uhci *c = u->c;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if ((epd[3] & 3) != 2 || !mps || mps > 64 || !(addr & 15))
        return -1;
    if (*ep_slot(u, addr))
        return 0;
    struct qh *q = qh_new(c, u, addr, 2, mps, BULK_BUF / mps + 1);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(c->d, BULK_BUF, 4096, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        qh_free(c, q);
        return -1;
    }
    q->buf_size = BULK_BUF;
    *ep_slot(u, addr) = q;
    qh_link(c, q);
    return 0;
}

static int bulk(struct udev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    struct uhci *c = u->c;
    struct qh *q = *ep_slot(u, addr);
    int in = addr & 0x80, moved = 0, packets = 0;
    *stalled = 0;
    if (!q || q->kind != 2 || len < 0 || len > BULK_BUF || c->dead)
        return -1;
    if (!in && len)
        memcpy(q->buf, buf, (size_t)len);
    int n = 0, at = 0, dt = q->toggle;
    do {                                /* a TD a packet (a zero-length one if len is 0) */
        int k = len - at < q->mps ? len - at : q->mps;
        at += k;
        td_fill(q, n, in ? PID_IN : PID_OUT, q->buf_bus + (uint64_t)(at - k), k, dt, at >= len, in);
        n++;
        dt ^= 1;
    } while (at < len);
    td_start(q, n);
    int r = td_wait(c, q, 0, n, ms, &moved, &packets, stalled);
    q->toggle ^= packets & 1;
    if (r < 0)
        return -1;
    if (in && moved)
        memcpy(buf, q->buf, (size_t)moved);
    return moved;
}

static int clear_halt(struct udev *u, int addr)
{
    struct qh *q = *ep_slot(u, addr);
    if (!q)
        return -1;
    qh_idle(q);
    q->toggle = 0;                      /* (CLEAR_FEATURE(HALT) resets the device's to DATA0 too) */
    return control(u, 0x02, 1, 0, addr, 0, 0) < 0 ? -1 : 0;
}

static void int_arm(struct qh *q)
{
    td_fill(q, 0, PID_IN, q->buf_bus, q->len, q->toggle, 1, 0);
    td_start(q, 1);
    q->live = 1;
}

static int interrupt_in(struct udev *u, const uint8_t *epd)
{
    struct uhci *c = u->c;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if (!(addr & 0x80) || (epd[3] & 3) != 3 || !mps || mps > 64)
        return -1;
    if (*ep_slot(u, addr))
        return 0;
    struct qh *q = qh_new(c, u, addr, 3, mps, 1);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(c->d, 64, 64, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        qh_free(c, q);
        return -1;
    }
    q->buf_size = 64;
    q->len = mps;
    *ep_slot(u, addr) = q;
    int_arm(q);
    qh_link(c, q);
    return 0;
}

static void scan_interrupts(struct uhci *c)
{
    for (struct qh *q = c->skel->next; q && q->kind == 3; q = q->next) {
        if (!q->live)
            continue;
        uint32_t st = td(q, 0)[1];
        if (st & S_ACTIVE)
            continue;
        if (st & S_ERRORS) {
            q->live = 0;                /* stalled or gone: the port says which */
            qh_idle(q);
            continue;
        }
        int got = (int)((st + 1) & 0x7FF);
        q->toggle ^= 1;
        usbhc_report(&q->dev->b, q->addr, q->buf, got);
        int_arm(q);
    }
}

static int u_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return control((struct udev *)u, type, req, value, index, data, len);
}
static int u_interrupt_in(struct usbdev *u, const uint8_t *epd) { return interrupt_in((struct udev *)u, epd); }
static int u_bulk_open(struct usbdev *u, const uint8_t *epd, const uint8_t *companion)
{
    return bulk_open((struct udev *)u, epd, companion);
}
static int u_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    return bulk((struct udev *)u, addr, buf, len, ms, stalled);
}
static int u_clear_halt(struct usbdev *u, int addr) { return clear_halt((struct udev *)u, addr); }
static const struct usbdev_ops dev_ops = { u_control, u_interrupt_in, u_bulk_open, u_bulk, u_clear_halt,
                                           0 /* (a bulk-IN stream: not yet) */, 0, 0, 0, 0, 0, 0 };

/* ---- devices ---- */

static void dev_free(struct usbhc *h, struct usbdev *ud)
{
    struct uhci *c = (struct uhci *)h;
    struct udev *u = (struct udev *)ud;
    usbdev_unlink(ud);
    for (int i = 0; i < 32; i++)
        if (u->ep[i]) {
            qh_unlink(c, u->ep[i]);
            qh_free(c, u->ep[i]);
        }
    if (u->ctl) {
        qh_unlink(c, u->ctl);
        qh_free(c, u->ctl);
    }
    if (u->address)
        c->used[u->address] = 0;
    free(u);
}

static int ctl_new(struct uhci *c, struct udev *u)
{
    if (u->ctl) {
        qh_unlink(c, u->ctl);
        qh_free(c, u->ctl);
    }
    if (!(u->ctl = qh_new(c, u, 0, 0, u->mps0, 4096 / u->mps0 + 2)))
        return -1;
    qh_link(c, u->ctl);
    return 0;
}

static void dev_new(struct usbhc *h, struct usbdev *hub, int p, int speed)
{
    struct uhci *c = (struct uhci *)h;
    struct udev *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->b.ops = &dev_ops;
    u->c = c;
    usbdev_link(h, &u->b, hub, p, speed);
    u->mps0 = 8;
    int a = 1;
    while (a < 128 && c->used[a])
        a++;
    if (a == 128 || ctl_new(c, u) < 0)
        goto fail;
    if (control(u, 0x80, 6, 0x100, 0, u->b.dev, 8) < 0)
        goto fail;
    if (control(u, 0, 5, a, 0, 0, 0) < 0)       /* SET_ADDRESS */
        goto fail;
    c->used[a] = 1;
    u->address = a;
    msleep(2);
    if (u->b.dev[7] == 8 || u->b.dev[7] == 16 || u->b.dev[7] == 32 || u->b.dev[7] == 64)
        u->mps0 = u->b.dev[7];
    if (ctl_new(c, u) < 0)
        goto fail;
    if (usbdev_enumerate(&u->b) == 0)
        return;
fail:
    fprintf(stderr, "uhci: port %d%s: the device did not enumerate\n", p, hub ? " of a hub" : "");
    dev_free(h, &u->b);
}

/* ---- the root hub's ports ---- */

static void scan_ports(struct uhci *c)
{
    for (int p = 1; p <= c->ports; p++) {
        uint16_t v = rd16(c, PORTSC(p));
        if (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE))
            wr16(c, PORTSC(p), (uint16_t)((v & P_KEEP) | (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE))));
        int there = v & P_CONNECT;
        if (c->h.root[p] && (!there || (v & P_CONNECT_CHANGE))) {
            dev_free(&c->h, c->h.root[p]);      /* gone (or out and in again) */
        }
        if (!there || c->h.root[p])
            continue;
        msleep(100);                    /* (the connection debounced) */
        if (!(rd16(c, PORTSC(p)) & P_CONNECT))
            continue;
        wr16(c, PORTSC(p), P_RESET);
        msleep(50);
        wr16(c, PORTSC(p), 0);
        msleep(1);
        for (int i = 0; i < 10; i++) {  /* enabled by hand after the reset */
            v = rd16(c, PORTSC(p));
            if (!(v & P_CONNECT))
                break;
            if (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE)) {
                wr16(c, PORTSC(p), (uint16_t)((v & P_KEEP) | (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE))));
                continue;
            }
            if (v & P_ENABLE)
                break;
            wr16(c, PORTSC(p), (uint16_t)((v & P_KEEP) | P_ENABLE));
            msleep(10);
        }
        v = rd16(c, PORTSC(p));
        if (!(v & P_CONNECT) || !(v & P_ENABLE))
            continue;
        msleep(10);                     /* reset recovery */
        dev_new(&c->h, 0, p, v & P_LOW_SPEED ? 2 : 1);
    }
}

static int pump(struct uhci *c, int ms)
{
    if (c->dead)
        return -1;
    if (c->irq >= 0) {
        struct pollfd p = { c->irq, POLLIN, 0 };
        if (poll(&p, 1, ms) == 1) {
            uint64_t n;
            if (read(c->irq, &n, 8) != 8)
                return -1;
        }
    } else if (ms > 0) {
        msleep(ms < 2 ? ms : 2);
    }
    uint16_t st = rd16(c, USBSTS);
    if (st & 0x1F)
        wr16(c, USBSTS, (uint16_t)(st & 0x1F));
    if (c->irq >= 0)
        vfiodev_irq_done(c->d, 0);
    if (st & (1u << 3 | 1u << 4)) {     /* host system error, host controller process error */
        fprintf(stderr, "uhci: the controller failed (USBSTS %#x)\n", st);
        c->dead = 1;
        return -1;
    }
    scan_interrupts(c);
    return 0;
}

static int run(struct usbhc *h, int ms)
{
    struct uhci *c = (struct uhci *)h;
    if (pump(c, ms) < 0)
        return -1;
    scan_ports(c);
    if (!c->dead)
        usbhc_hubs(h);
    return c->dead ? -1 : 0;
}

static int fd(struct usbhc *h) { return ((struct uhci *)h)->irq; }

static void stop(struct usbhc *h)
{
    struct uhci *c = (struct uhci *)h;
    for (int p = 1; p <= c->ports; p++)
        if (c->h.root[p])
            dev_free(h, c->h.root[p]);
    wr16(c, USBCMD, 0);
    free(c);
}

static const struct usbhc_ops hc_ops = { "UHCI", run, fd, stop, dev_new, dev_free, 0 };

struct usbhc *uhci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    const char *w = "";
    struct uhci *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    c->h.ops = &hc_ops;
    c->h.cb = ops;
    c->d = d;
    c->irq = -1;
    c->bar = 4;
    uint64_t size;
    vfiodev_cfg_write32(d, 4, vfiodev_cfg_read32(d, 4) | 3);    /* I/O and memory space (bus master: once reset) */
    if (vfiodev_io_bar(d, c->bar, &size) < 0 || size < 0x14) {
        w = "BAR 4 (its I/O ports)";
        goto fail;
    }
    /* legacy support off (the firmware's keyboard emulation and its SMIs),
       its status bits cleared */
    uint32_t leg = vfiodev_cfg_read32(d, LEGSUP);
    vfiodev_cfg_write32(d, LEGSUP, (leg & 0xFFFF0000u) | 0x8F00);
    wr16(c, USBINTR, 0);
    wr16(c, USBCMD, 0);                 /* stopped, then a global reset, then the controller's */
    msleep(2);
    wr16(c, USBCMD, 4);
    msleep(50);
    wr16(c, USBCMD, 0);
    msleep(10);
    wr16(c, USBCMD, 2);
    w = "reset";
    int i = 0;
    while (i++ < 100 && (rd16(c, USBCMD) & 2))
        msleep(1);
    if (rd16(c, USBCMD) & 2)
        goto fail;
    vfiodev_bus_master(d, 1);           /* (reset: no old schedule left to run) */
    /* the ports: as many as answer like a port (bit 7 set, not all ones) */
    for (c->ports = 0; c->ports < MAX_PORTS && 0x10 + 2 * c->ports + 2 <= (int)size; c->ports++) {
        uint16_t v = rd16(c, PORTSC(c->ports + 1));
        if (!(v & P_ALWAYS) || v == 0xFFFF)
            break;
    }
    w = "DMA memory";
    if (!(c->frames = vfiodev_dma_alloc(d, 4096, 4096, 0, &c->frames_bus)) || c->frames_bus >> 32
        || !(c->ctl_buf = vfiodev_dma_alloc(d, 4096, 4096, 0, &c->ctl_bus)) || c->ctl_bus >> 32
        || !(c->skel = qh_new(c, 0, 0, 1, 0, 0)))
        goto fail;
    for (int k = 0; k < 1024; k++)
        c->frames[k] = (uint32_t)c->skel->bus | LINK_QH;
    __sync_synchronize();
    wr32(c, FRBASEADD, (uint32_t)c->frames_bus);
    wr16(c, FRNUM, 0);
    vfiodev_io_write(d, c->bar, SOFMOD, 1, 64);
    wr16(c, USBSTS, 0x3F);
    c->irq = vfiodev_irq(d, 0);         /* (else: polling) */
    vfiodev_cfg_write32(d, LEGSUP, (vfiodev_cfg_read32(d, LEGSUP) & 0xFFFF0000u) | 0x2000);  /* to the pin */
    wr16(c, USBINTR, 0x0F);             /* timeout/CRC, resume, completion, short packet */
    wr16(c, USBCMD, 1u << 7 | 1u << 6 | 1);    /* 64-byte packets, configured, run */
    w = "start";
    msleep(2);
    if (rd16(c, USBSTS) & (1u << 5))
        goto fail;
    return &c->h;
fail:
    if (why)
        *why = w;
    free(c);
    errno = errno ? errno : EIO;
    return 0;
}
