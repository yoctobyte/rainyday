/* ohci: a USB 1.1 host controller (OHCI, OpenHCI release 1.0a) for usb.c:
   full and low speed devices, the USB 1.1 controller of non-Intel chipsets
   (and the companion of their EHCI). The specification's names: the HCCA
   (the frame's interrupt table, the done queue's head), endpoint
   descriptors (EDs) on three lists (control, bulk, periodic) and general
   transfer descriptors (TDs). Each ED here has its TDs in a ring after it,
   in one block of DMA memory; a transfer fills the ring from the empty TD
   at its tail on, and is done when the controller's head reaches the new
   tail. Every frame's interrupt table entry reaches one chain of the
   interrupt EDs. The controller keeps each endpoint's data toggle in its
   ED. */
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
#define BULK_BUF 65536
#define BULK_TD 8192                    /* a bulk TD's bytes (a TD may cross one page boundary) */
#define CTL_BUF 8192                    /* setup packet at 0, the data stage at 64 */

/* operational registers */
enum { HC_REVISION = 0x00, HC_CONTROL = 0x04, HC_COMMAND = 0x08, HC_INT_STATUS = 0x0C, HC_INT_ENABLE = 0x10,
       HC_INT_DISABLE = 0x14, HC_HCCA = 0x18, HC_CONTROL_HEAD = 0x20, HC_CONTROL_CURRENT = 0x24,
       HC_BULK_HEAD = 0x28, HC_BULK_CURRENT = 0x2C, HC_FM_INTERVAL = 0x34, HC_PERIODIC_START = 0x40,
       HC_RH_A = 0x48, HC_RH_B = 0x4C, HC_RH_STATUS = 0x50, HC_RH_PORT1 = 0x54 };
#define RH_PORT(p) (HC_RH_PORT1 + 4 * ((p) - 1))
/* HcControl */
#define CTL_CBSR 3u                     /* control to bulk: 4 to 1 */
#define CTL_PLE (1u << 2)
#define CTL_CLE (1u << 4)
#define CTL_BLE (1u << 5)
#define CTL_OPERATIONAL (2u << 6)
#define CTL_IR (1u << 8)                /* interrupts routed to SMM: the firmware owns it */
/* HcCommandStatus */
#define CMD_HCR 1u
#define CMD_CLF 2u
#define CMD_BLF 4u
#define CMD_OCR 8u
/* interrupts */
#define I_SO 1u
#define I_WDH 2u
#define I_UE 0x10u
#define I_RHSC 0x40u
#define I_MIE (1u << 31)
/* HcRhPortStatus: read */
#define P_CONNECT 1u
#define P_ENABLE 2u
#define P_LOW_SPEED (1u << 9)
#define P_CONNECT_CHANGE (1u << 16)
#define P_RESET_CHANGE (1u << 20)
#define P_CHANGES (0x1Fu << 16)
/* HcRhPortStatus: written */
#define P_SET_RESET (1u << 4)
#define P_SET_POWER (1u << 8)
/* an ED's dword 0 */
#define ED_LOW_SPEED (1u << 13)
#define ED_SKIP (1u << 14)
/* an ED's head pointer */
#define ED_HALTED 1u
#define ED_CARRY 2u
/* a TD's dword 0 */
#define TD_ROUNDING (1u << 18)          /* a short packet ends it without an error */
#define TD_SETUP 0u
#define TD_OUT (1u << 19)
#define TD_IN (2u << 19)
#define TD_NO_DI (7u << 21)             /* (no interrupt when it is done) */
#define TD_DATA0 (2u << 24)
#define TD_DATA1 (3u << 24)             /* (else: the toggle carried in the ED) */
#define TD_NOT_ACCESSED (15u << 28)
#define CC_STALL 4
#define CC_UNDERRUN 9                   /* a short packet in a TD without rounding */

struct odev;

/* an ED (16 bytes) at 0 of its block, its ring of TDs from 16 */
struct ed {
    struct ed *next;                    /* on its list */
    struct odev *dev;                   /* whose (0: a list's own head) */
    volatile uint32_t *hw;
    uint64_t bus;
    size_t size;
    int ring;                           /* TDs in the ring */
    int tail;                           /* the empty one the controller stops at */
    int start, ntd;                     /* the transfer out: its first TD, how many */
    int first_data, ndata;              /* its data TDs */
    int addr, kind, mps;                /* endpoint address; 0 control, 2 bulk, 3 interrupt */
    uint8_t *buf;
    uint64_t buf_bus;
    int buf_size, len;
    int live;
    uint32_t tdbus[16];                 /* the transfer's TDs: their buffers' bus addresses, lengths */
    int tdlen[16];
};

struct odev {
    struct usbdev b;
    struct ohci *c;
    int address, mps0;
    struct ed *ctl;
    struct ed *ep[32];
};

struct ohci {
    struct usbhc h;
    struct vfiodev *d;
    volatile uint32_t *r;
    int ports, irq, dead;
    volatile uint32_t *hcca;
    uint64_t hcca_bus;
    struct ed *ctl_head, *bulk_head, *int_head;  /* each list's first ED: empty, skipped */
    uint8_t *ctl_buf;
    uint64_t ctl_bus;
    uint8_t used[128];
};

static uint32_t rd(struct ohci *c, int o) { return c->r[o / 4]; }
static void wr(struct ohci *c, int o, uint32_t v) { c->r[o / 4] = v; }

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static volatile uint32_t *td(struct ed *q, int i) { return q->hw + (16 + 16 * i) / 4; }
static uint32_t td_bus(struct ed *q, int i) { return (uint32_t)q->bus + (uint32_t)(16 + 16 * i); }
static int td_index(struct ed *q, uint32_t bus) { return (int)(((bus & ~15u) - (uint32_t)q->bus - 16) / 16); }

/* ---- endpoint descriptors ---- */

static uint32_t ed_dword0(struct ed *q)
{
    struct odev *u = q->dev;
    if (!u)
        return ED_SKIP;
    return (uint32_t)u->address | (uint32_t)(q->addr & 15) << 7 | (u->b.speed == 2 ? ED_LOW_SPEED : 0)
         | (uint32_t)q->mps << 16;
}

static struct ed *ed_new(struct ohci *c, struct odev *u, int addr, int kind, int mps, int ring)
{
    struct ed *q = calloc(1, sizeof *q);
    if (!q)
        return 0;
    q->size = (size_t)(16 + 16 * ring + 4095) & ~(size_t)4095;
    if (!(q->hw = vfiodev_dma_alloc(c->d, q->size, 4096, 0, &q->bus)) || q->bus >> 32) {
        if (q->hw)
            vfiodev_dma_free(c->d, (void *)q->hw, q->size);
        free(q);
        return 0;
    }
    q->dev = u;
    q->ring = ring;
    q->addr = addr;
    q->kind = kind;
    q->mps = mps;
    for (int i = 0; i < ring; i++)
        td(q, i)[2] = td_bus(q, (i + 1) % ring);
    q->hw[0] = ed_dword0(q);
    q->hw[1] = td_bus(q, 0);            /* (tail = head: nothing to do) */
    q->hw[2] = td_bus(q, 0);
    q->hw[3] = 0;
    return q;
}

static void ed_free(struct ohci *c, struct ed *q)
{
    if (!q)
        return;
    if (q->buf)
        vfiodev_dma_free(c->d, q->buf, (size_t)q->buf_size);
    vfiodev_dma_free(c->d, (void *)q->hw, q->size);
    free(q);
}

static struct ed *list_head(struct ohci *c, int kind)
{
    return kind == 0 ? c->ctl_head : kind == 2 ? c->bulk_head : c->int_head;
}

static void ed_link(struct ohci *c, struct ed *q)
{
    struct ed *p = list_head(c, q->kind);
    q->next = p->next;
    q->hw[3] = p->hw[3];
    __sync_synchronize();
    p->next = q;
    p->hw[3] = (uint32_t)q->bus;
    __sync_synchronize();
}

/* off its list; once the controller cannot be on it any more (a control
   or bulk list's current ED is kept from one frame to the next: that list
   is stopped for a frame, and its current ED moved off this one) */
static void ed_unlink(struct ohci *c, struct ed *q)
{
    struct ed *p = list_head(c, q->kind);
    while (p->next && p->next != q)
        p = p->next;
    if (p->next != q)
        return;
    q->hw[0] |= ED_SKIP;
    p->hw[3] = q->hw[3];
    p->next = q->next;
    __sync_synchronize();
    if (c->dead)
        return;
    if (q->kind == 3) {
        msleep(2);
        return;
    }
    uint32_t enable = q->kind == 0 ? CTL_CLE : CTL_BLE;
    int current = q->kind == 0 ? HC_CONTROL_CURRENT : HC_BULK_CURRENT;
    wr(c, HC_CONTROL, rd(c, HC_CONTROL) & ~enable);
    msleep(2);
    if ((rd(c, current) & ~15u) == (uint32_t)q->bus)
        wr(c, current, 0);              /* (0: the list from its head again) */
    wr(c, HC_CONTROL, rd(c, HC_CONTROL) | enable);
}

/* ---- transfers ---- */

static void td_fill(struct ed *q, int slot, uint32_t dword0, uint64_t at, int len)
{
    volatile uint32_t *t = td(q, slot);
    t[1] = len ? (uint32_t)at : 0;
    t[3] = len ? (uint32_t)at + (uint32_t)len - 1 : 0;
    t[2] = td_bus(q, (slot + 1) % q->ring);
    __sync_synchronize();
    t[0] = dword0 | TD_NOT_ACCESSED;
}

/* the TDs filled (by td_fill, from q->tail on, n of them): handed to the
   controller by moving the tail on past them */
static void td_start(struct ohci *c, struct ed *q, int n, int first_data, int ndata)
{
    q->start = q->tail;
    q->ntd = n;
    q->first_data = first_data;
    q->ndata = ndata;
    q->tail = (q->tail + n) % q->ring;
    __sync_synchronize();
    q->hw[1] = td_bus(q, q->tail);
    __sync_synchronize();
    if (q->kind == 0)
        wr(c, HC_COMMAND, CMD_CLF);
    else if (q->kind == 2)
        wr(c, HC_COMMAND, CMD_BLF);
}

/* data TD k of the transfer (0: the first): the bytes it moved */
static int td_moved(struct ed *q, int k)
{
    int i = (q->start + q->first_data + k) % q->ring;
    uint32_t cbp = td(q, i)[1];
    if (!cbp)
        return q->tdlen[k];
    /* the controller's pointer: within the TD's own bytes, or none moved (0038) */
    return cbp >= q->tdbus[k] && cbp - q->tdbus[k] <= (uint32_t)q->tdlen[k] ? (int)(cbp - q->tdbus[k]) : 0;
}

/* nothing more on q: its head moved to its tail (the ED halted or
   skipped: the controller leaves it alone), the toggle that comes next
   kept, or (toggle0) DATA0 */
static void ed_clear(struct ohci *c, struct ed *q, int toggle0)
{
    uint32_t h = q->hw[2];
    if (!(h & ED_HALTED)) {
        q->hw[0] |= ED_SKIP;            /* (stopped first: a frame later it is past) */
        __sync_synchronize();
        if (!c->dead)
            msleep(2);
        h = q->hw[2];
    }
    uint32_t carry = h & ED_CARRY;
    int i = td_index(q, h);
    if ((h & ~15u) != td_bus(q, q->tail) && i >= 0 && i < q->ring && (td(q, i)[0] & (2u << 24)))
        carry = td(q, i)[0] & (1u << 24) ? ED_CARRY : 0;    /* (part of a TD done: its toggle) */
    if (toggle0)
        carry = 0;
    q->hw[2] = td_bus(q, q->tail) | carry;
    __sync_synchronize();
    q->hw[0] = ed_dword0(q);
    __sync_synchronize();
}

/* how the transfer on q stands: 0 going; 1 done (*moved: the data bytes);
   -1 failed (*stalled) */
static int td_state(struct ohci *c, struct ed *q, int *moved, int *stalled)
{
    *stalled = 0;
    uint32_t h = q->hw[2];
    int done = (td_index(q, h) - q->start + q->ring) % q->ring;
    if (!(h & ED_HALTED)) {
        if ((h & ~15u) != td_bus(q, q->tail))
            return 0;
        done = q->ntd;
    }
    int failed = h & ED_HALTED ? done - 1 : -1;         /* (the TD it halted on: retired, the head past it) */
    int n = 0;
    for (int k = 0; k < q->ndata && q->first_data + k < done; k++) {
        if (q->first_data + k == failed) {
            n += td_moved(q, k);
            break;
        }
        n += td_moved(q, k);
    }
    *moved = n;
    if (failed < 0)
        return 1;
    int cc = (int)(td(q, (q->start + failed) % q->ring)[0] >> 28);
    ed_clear(c, q, 0);
    if (cc == CC_UNDERRUN && failed >= q->first_data && failed < q->first_data + q->ndata)
        return 1;                       /* a short packet: the transfer ends there */
    *stalled = cc == CC_STALL;
    return -1;
}

static int pump(struct ohci *c, int ms);

/* wait up to ms for the transfer on q: 1 done, -1 failed or timed out */
static int td_wait(struct ohci *c, struct ed *q, int ms, int *moved, int *stalled)
{
    int r = 0, late = 0;                /* (late: looked at once more, whatever kept us) */
    for (long long end = usbhc_ms() + ms; (r = td_state(c, q, moved, stalled)) == 0 && !late && !c->dead;) {
        late = usbhc_ms() >= end;
        pump(c, late ? 0 : 2);
    }
    if (r == 0) {
        ed_clear(c, q, 0);              /* timed out: the rest taken back */
        return -1;
    }
    return r;
}

static int control(struct odev *u, int type, int req, int value, int index, void *data, int len)
{
    struct ohci *c = u->c;
    struct ed *q = u->ctl;
    int in = type & 0x80, moved = 0, stalled;
    if (len < 0 || len > CTL_BUF - 64 || !q || c->dead)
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
    int s = q->tail, n = 0;
    if (len) {                          /* (the data and status stages first: the setup TD hands them over) */
        q->tdbus[0] = (uint32_t)c->ctl_bus + 64;
        q->tdlen[0] = len;
        td_fill(q, (s + 1) % q->ring, (in ? TD_IN | TD_ROUNDING : TD_OUT) | TD_NO_DI | TD_DATA1, c->ctl_bus + 64, len);
        n = 1;
    }
    td_fill(q, (s + 1 + n) % q->ring, (len && in ? TD_OUT : TD_IN) | TD_DATA1, 0, 0);
    td_fill(q, s, TD_SETUP | TD_NO_DI | TD_DATA0, c->ctl_bus, 8);
    td_start(c, q, n + 2, 1, n);
    if (td_wait(c, q, 1000, &moved, &stalled) < 0)
        return -1;
    if (in && moved)
        memcpy(data, c->ctl_buf + 64, (size_t)moved);
    return in ? moved : len;
}

static struct ed **ep_slot(struct odev *u, int addr) { return &u->ep[(addr & 15) * 2 + (addr & 0x80 ? 1 : 0)]; }

static int bulk_open(struct odev *u, const uint8_t *epd, const uint8_t *companion)
{
    (void)companion;
    struct ohci *c = u->c;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if ((epd[3] & 3) != 2 || !mps || mps > 64 || !(addr & 15))
        return -1;
    if (*ep_slot(u, addr))
        return 0;
    struct ed *q = ed_new(c, u, addr, 2, mps, BULK_BUF / BULK_TD + 2);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(c->d, BULK_BUF, 4096, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        ed_free(c, q);
        return -1;
    }
    q->buf_size = BULK_BUF;
    *ep_slot(u, addr) = q;
    ed_link(c, q);
    return 0;
}

static int bulk(struct odev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    struct ohci *c = u->c;
    struct ed *q = *ep_slot(u, addr);
    int in = addr & 0x80, moved = 0;
    *stalled = 0;
    if (!q || q->kind != 2 || len < 0 || len > BULK_BUF || c->dead)
        return -1;
    if (!in && len)
        memcpy(q->buf, buf, (size_t)len);
    int s = q->tail, n = 0, at = 0;
    do {                                /* a TD per 8 KiB (one zero-length TD if len is 0); a short
                                           packet before the last one halts the ED: the end */
        int k = len - at < BULK_TD ? len - at : BULK_TD;
        q->tdbus[n] = (uint32_t)q->buf_bus + (uint32_t)at;
        q->tdlen[n] = k;
        at += k;
        n++;
    } while (at < len);
    for (int i = n - 1; i >= 0; i--)    /* (the first last: it hands them all over) */
        td_fill(q, (s + i) % q->ring, (in ? TD_IN : TD_OUT) | (i == n - 1 ? TD_ROUNDING : TD_NO_DI),
                q->tdbus[i], q->tdlen[i]);
    td_start(c, q, n, 0, n);
    if (td_wait(c, q, ms, &moved, stalled) < 0)
        return -1;
    if (in && moved)
        memcpy(buf, q->buf, (size_t)moved);
    return moved;
}

static int clear_halt(struct odev *u, int addr)
{
    struct ed *q = *ep_slot(u, addr);
    if (!q)
        return -1;
    ed_clear(u->c, q, 1);               /* (CLEAR_FEATURE(HALT) resets the device's to DATA0 too) */
    return control(u, 0x02, 1, 0, addr, 0, 0) < 0 ? -1 : 0;
}

static void int_arm(struct ohci *c, struct ed *q)
{
    q->tdbus[0] = (uint32_t)q->buf_bus;
    q->tdlen[0] = q->len;
    td_fill(q, q->tail, TD_IN | TD_ROUNDING, q->buf_bus, q->len);
    td_start(c, q, 1, 0, 1);
    q->live = 1;
}

static int interrupt_in(struct odev *u, const uint8_t *epd)
{
    struct ohci *c = u->c;
    int addr = epd[2], mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if (!(addr & 0x80) || (epd[3] & 3) != 3 || !mps || mps > 64)
        return -1;
    if (*ep_slot(u, addr))
        return 0;
    struct ed *q = ed_new(c, u, addr, 3, mps, 4);
    if (!q)
        return -1;
    if (!(q->buf = vfiodev_dma_alloc(c->d, 64, 64, 0, &q->buf_bus)) || q->buf_bus >> 32) {
        ed_free(c, q);
        return -1;
    }
    q->buf_size = 64;
    q->len = mps;
    *ep_slot(u, addr) = q;
    int_arm(c, q);
    ed_link(c, q);
    return 0;
}

static void scan_interrupts(struct ohci *c)
{
    for (struct ed *q = c->int_head->next; q; q = q->next) {
        if (!q->live)
            continue;
        int moved = 0, stalled;
        int r = td_state(c, q, &moved, &stalled);
        if (r == 0)
            continue;
        if (r < 0) {
            q->live = 0;                /* stalled or gone: the port says which */
            continue;
        }
        usbhc_report(&q->dev->b, q->addr, q->buf, moved);
        int_arm(c, q);
    }
}

static int u_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return control((struct odev *)u, type, req, value, index, data, len);
}
static int u_interrupt_in(struct usbdev *u, const uint8_t *epd) { return interrupt_in((struct odev *)u, epd); }
static int u_bulk_open(struct usbdev *u, const uint8_t *epd, const uint8_t *companion)
{
    return bulk_open((struct odev *)u, epd, companion);
}
static int u_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    return bulk((struct odev *)u, addr, buf, len, ms, stalled);
}
static int u_clear_halt(struct usbdev *u, int addr) { return clear_halt((struct odev *)u, addr); }
static const struct usbdev_ops dev_ops = { u_control, u_interrupt_in, u_bulk_open, u_bulk, u_clear_halt,
                                           0 /* (a bulk-IN stream: not yet) */, 0, 0, 0, 0, 0, 0 };

/* ---- devices ---- */

static void dev_free(struct usbhc *h, struct usbdev *ud)
{
    struct ohci *c = (struct ohci *)h;
    struct odev *u = (struct odev *)ud;
    usbdev_unlink(ud);
    for (int i = 0; i < 32; i++)
        if (u->ep[i]) {
            ed_unlink(c, u->ep[i]);
            ed_free(c, u->ep[i]);
        }
    if (u->ctl) {
        ed_unlink(c, u->ctl);
        ed_free(c, u->ctl);
    }
    if (u->address)
        c->used[u->address] = 0;
    free(u);
}

static void dev_new(struct usbhc *h, struct usbdev *hub, int p, int speed)
{
    struct ohci *c = (struct ohci *)h;
    struct odev *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->b.ops = &dev_ops;
    u->c = c;
    usbdev_link(h, &u->b, hub, p, speed);
    u->mps0 = 8;
    int a = 1;
    while (a < 128 && c->used[a])
        a++;
    if (a == 128 || !(u->ctl = ed_new(c, u, 0, 0, u->mps0, 8)))
        goto fail;
    ed_link(c, u->ctl);
    if (control(u, 0x80, 6, 0x100, 0, u->b.dev, 8) < 0)
        goto fail;
    if (control(u, 0, 5, a, 0, 0, 0) < 0)       /* SET_ADDRESS */
        goto fail;
    c->used[a] = 1;
    u->address = a;
    msleep(2);
    if (u->b.dev[7] == 8 || u->b.dev[7] == 16 || u->b.dev[7] == 32 || u->b.dev[7] == 64)
        u->mps0 = u->b.dev[7];
    u->ctl->mps = u->mps0;
    u->ctl->hw[0] = ed_dword0(u->ctl);  /* (idle: its new address and packet size) */
    __sync_synchronize();
    if (usbdev_enumerate(&u->b) == 0)
        return;
fail:
    fprintf(stderr, "ohci: port %d%s: the device did not enumerate\n", p, hub ? " of a hub" : "");
    dev_free(h, &u->b);
}

/* ---- the root hub's ports ---- */

static void scan_ports(struct ohci *c)
{
    for (int p = 1; p <= c->ports; p++) {
        uint32_t v = rd(c, RH_PORT(p));
        if (v & P_CHANGES)
            wr(c, RH_PORT(p), v & P_CHANGES);
        int there = v & P_CONNECT;
        if (c->h.root[p] && (!there || (v & P_CONNECT_CHANGE)))
            dev_free(&c->h, c->h.root[p]);      /* gone (or out and in again) */
        if (!there || c->h.root[p])
            continue;
        msleep(100);                    /* (the connection debounced) */
        if (!(rd(c, RH_PORT(p)) & P_CONNECT))
            continue;
        wr(c, RH_PORT(p), P_SET_RESET);
        for (int i = 0; i < 20 && !(rd(c, RH_PORT(p)) & P_RESET_CHANGE); i++)
            msleep(5);
        wr(c, RH_PORT(p), P_RESET_CHANGE);
        v = rd(c, RH_PORT(p));
        if (!(v & P_CONNECT) || !(v & P_ENABLE))
            continue;
        msleep(10);                     /* reset recovery */
        dev_new(&c->h, 0, p, v & P_LOW_SPEED ? 2 : 1);
    }
}

static int pump(struct ohci *c, int ms)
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
    uint32_t st = rd(c, HC_INT_STATUS) & 0x7F;
    if (st & I_WDH)
        c->hcca[0x84 / 4] = 0;          /* (the done queue: not used; the controller may write it again) */
    if (st)
        wr(c, HC_INT_STATUS, st);
    if (c->irq >= 0)
        vfiodev_irq_done(c->d, 0);
    if (st & I_UE) {
        fprintf(stderr, "ohci: the controller failed (an unrecoverable error)\n");
        c->dead = 1;
        return -1;
    }
    scan_interrupts(c);
    return 0;
}

static int run(struct usbhc *h, int ms)
{
    struct ohci *c = (struct ohci *)h;
    if (pump(c, ms) < 0)
        return -1;
    scan_ports(c);
    if (!c->dead)
        usbhc_hubs(h);
    return c->dead ? -1 : 0;
}

static int fd(struct usbhc *h) { return ((struct ohci *)h)->irq; }

static void stop(struct usbhc *h)
{
    struct ohci *c = (struct ohci *)h;
    for (int p = 1; p <= c->ports; p++)
        if (c->h.root[p])
            dev_free(h, c->h.root[p]);
    wr(c, HC_INT_DISABLE, ~0u);
    wr(c, HC_CONTROL, 0);               /* (USB reset: the lists stopped) */
    free(c);
}

static const struct usbhc_ops hc_ops = { "OHCI", run, fd, stop, dev_new, dev_free, 0 };

struct usbhc *ohci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    const char *w = "";
    struct ohci *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    c->h.ops = &hc_ops;
    c->h.cb = ops;
    c->d = d;
    c->irq = -1;
    uint64_t size;
    vfiodev_cfg_write32(d, 4, vfiodev_cfg_read32(d, 4) | 2);    /* memory space (bus master: once reset) */
    if (!(c->r = vfiodev_bar(d, 0, &size)) || size < 0x58) {
        w = "BAR 0";
        goto fail;
    }
    w = "revision";
    if ((rd(c, HC_REVISION) & 0xFF) != 0x10)
        goto fail;
    if (rd(c, HC_CONTROL) & CTL_IR) {   /* the firmware's: asked to let go */
        wr(c, HC_COMMAND, CMD_OCR);
        for (int i = 0; i < 100 && (rd(c, HC_CONTROL) & CTL_IR); i++)
            msleep(10);
        if (rd(c, HC_CONTROL) & CTL_IR)
            fprintf(stderr, "ohci: the firmware did not let go of the controller (going on)\n");
    }
    wr(c, HC_INT_DISABLE, ~0u);
    wr(c, HC_CONTROL, 0);               /* USB reset (the devices see a bus reset) */
    msleep(50);
    w = "DMA memory";
    if (!(c->hcca = vfiodev_dma_alloc(d, 4096, 4096, 0, &c->hcca_bus)) || c->hcca_bus >> 32
        || !(c->ctl_buf = vfiodev_dma_alloc(d, CTL_BUF, 4096, 0, &c->ctl_bus)) || c->ctl_bus >> 32
        || !(c->ctl_head = ed_new(c, 0, 0, 0, 0, 1)) || !(c->bulk_head = ed_new(c, 0, 0, 2, 0, 1))
        || !(c->int_head = ed_new(c, 0, 0, 3, 0, 1)))
        goto fail;
    for (int k = 0; k < 32; k++)
        c->hcca[k] = (uint32_t)c->int_head->bus;
    __sync_synchronize();
    uint32_t fi = rd(c, HC_FM_INTERVAL) & 0x3FFF;
    if (fi < 11000 || fi > 13000)
        fi = 11999;                     /* (1 ms in bit times) */
    w = "reset";
    wr(c, HC_COMMAND, CMD_HCR);
    for (int i = 0; i < 100 && (rd(c, HC_COMMAND) & CMD_HCR); i++)
        msleep(1);
    if (rd(c, HC_COMMAND) & CMD_HCR)
        goto fail;
    /* suspended now: operational again within 2 ms */
    vfiodev_bus_master(d, 1);           /* (reset: no old list left to run) */
    wr(c, HC_HCCA, (uint32_t)c->hcca_bus);
    wr(c, HC_CONTROL_HEAD, (uint32_t)c->ctl_head->bus);
    wr(c, HC_BULK_HEAD, (uint32_t)c->bulk_head->bus);
    wr(c, HC_FM_INTERVAL, ((rd(c, HC_FM_INTERVAL) & (1u << 31)) ^ (1u << 31)) | ((fi - 210) * 6 / 7) << 16 | fi);
    wr(c, HC_PERIODIC_START, fi * 9 / 10);
    wr(c, HC_CONTROL, CTL_CBSR | CTL_PLE | CTL_CLE | CTL_BLE | CTL_OPERATIONAL);
    w = "start";
    msleep(2);
    if ((rd(c, HC_CONTROL) & (3u << 6)) != CTL_OPERATIONAL)
        goto fail;
    /* the ports, powered (all together, and each: whichever the board switches) */
    uint32_t a = rd(c, HC_RH_A);
    c->ports = (int)(a & 0xFF) > MAX_PORTS ? MAX_PORTS : (int)(a & 0xFF);
    wr(c, HC_RH_STATUS, 1u << 16);
    for (int p = 1; p <= c->ports; p++)
        wr(c, RH_PORT(p), P_SET_POWER);
    int good = (int)(a >> 24) * 2;
    msleep(good < 20 ? 20 : good);
    wr(c, HC_INT_STATUS, 0x7F);
    c->irq = vfiodev_irq(d, 0);         /* (else: polling) */
    wr(c, HC_INT_ENABLE, I_MIE | I_WDH | I_UE | I_RHSC | I_SO);
    return &c->h;
fail:
    if (why)
        *why = w;
    free(c);
    errno = errno ? errno : EIO;
    return 0;
}
