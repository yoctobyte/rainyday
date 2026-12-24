/* dwc2: a USB 2.0 host controller of the Synopsys DesignWare "OTG" kind
   for usb.c: the one in a Raspberry Pi 1, 2, 3 or Zero (BCM2835's, and
   many other chips'), which the kernel gives out as /dev/vfio/platform-N.
   High, full and low speed, one root port.

   Unlike the PC's controllers it walks no lists: it has a few host channels
   (eight on the Raspberry Pi), and each carries one transfer to one
   endpoint: the driver writes its size, its memory and its endpoint, and
   the channel halts when it is done or something is wrong. Here a pipe is
   an endpoint, and a transfer on it goes in pieces, each a channel's worth.
   NAKs of control and bulk endpoints the controller retries by itself; an
   interrupt endpoint's halts the channel, and the pipe asks again when its
   interval has passed (a timer descriptor beside the interrupt's).
   Channel 0 is for the transfers someone waits for, one at a time; the
   others for interrupt endpoints and streams.

   A full or low speed device behind a high speed hub is reached through
   that hub's transaction translator: each packet a start-split and then
   complete-splits until the hub has the answer. An interrupt endpoint there
   is asked with control-type splits: the device sees the same tokens, and
   the hub keeps the answer until it is fetched, where the periodic kind
   wants its complete-splits in given microframes, which a process cannot
   promise. (QEMU's controller has no splits: that path is not tested.)

   Names and bits as in Linux's and NetBSD's headers for it; the vendor's
   databook is not public. */
#define _GNU_SOURCE
#include "usbhc.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define MAX_CH 16
#define BULK_BUF 65536
#define PIECE 32768                     /* a channel's most (its counters: 19 bits of bytes, 10 of packets) */
#define MAX_PACKETS 511
#define CTL_BUF 8192                    /* setup packet at 0, the data stage at 64 */

enum { GAHBCFG = 0x08, GUSBCFG = 0x0C, GRSTCTL = 0x10, GINTSTS = 0x14, GINTMSK = 0x18, GRXFSIZ = 0x24,
       GNPTXFSIZ = 0x28, GSNPSID = 0x40, GHWCFG2 = 0x48, GHWCFG3 = 0x4C, HPTXFSIZ = 0x100, HCFG = 0x400,
       HFIR = 0x404, HFNUM = 0x408, HAINT = 0x414, HAINTMSK = 0x418, HPRT0 = 0x440, PCGCTL = 0xE00 };
#define HC(n) (0x500 + 0x20 * (n))
enum { HCCHAR = 0x00, HCSPLT = 0x04, HCINT = 0x08, HCINTMSK = 0x0C, HCTSIZ = 0x10, HCDMA = 0x14 };

#define AHB_INTERRUPTS 1u
#define AHB_INCR4 (3u << 1)
#define AHB_BCM_WAIT (1u << 4)          /* (the BCM2835 has its own meaning for these bits: writes waited for) */
#define AHB_DMA (1u << 5)
#define USB_PHYIF16 (1u << 3)
#define USB_ULPI (1u << 4)
#define USB_FORCE_HOST (1u << 29)
#define RST_CORE 1u
#define RST_RXFIFO (1u << 4)
#define RST_TXFIFO (1u << 5)
#define RST_ALL_TX (16u << 6)
#define RST_IDLE (1u << 31)
#define G_HOST_MODE 1u
#define G_PORT (1u << 24)
#define G_CHANNELS (1u << 25)
#define G_DISCONNECT (1u << 29)
/* HPRT0 */
#define P_CONNECT 1u
#define P_CONNECT_CHANGE (1u << 1)
#define P_ENABLE (1u << 2)              /* (written: disabled) */
#define P_ENABLE_CHANGE (1u << 3)
#define P_OVER_CHANGE (1u << 5)
#define P_RESET (1u << 8)
#define P_POWER (1u << 12)
#define P_SPEED(v) ((v) >> 17 & 3)      /* 0 high, 1 full, 2 low */
#define P_WRITTEN (P_CONNECT_CHANGE | P_ENABLE | P_ENABLE_CHANGE | P_OVER_CHANGE)
/* HCCHAR */
#define C_IN (1u << 15)
#define C_LOW (1u << 17)
#define C_ODD (1u << 29)
#define C_DISABLE (1u << 30)
#define C_ENABLE (1u << 31)
/* HCSPLT */
#define S_ALL (3u << 14)
#define S_COMPLETE (1u << 16)
#define S_ENABLE (1u << 31)
/* HCINT */
#define I_DONE 1u
#define I_HALTED (1u << 1)
#define I_AHB (1u << 2)
#define I_STALL (1u << 3)
#define I_NAK (1u << 4)
#define I_ACK (1u << 5)
#define I_NYET (1u << 6)
#define I_XACT (1u << 7)
#define I_BABBLE (1u << 8)
#define I_OVERRUN (1u << 9)
#define I_TOGGLE (1u << 10)
/* HCTSIZ */
#define T_BYTES(v) ((v) & 0x7FFFF)
#define T_PACKETS(v) ((v) >> 19 & 0x3FF)
#define T_PID(v) ((v) >> 29 & 3)
#define T_PING (1u << 31)
enum { DATA0 = 0, DATA1 = 2, SETUP = 3 };

enum { CONTROL = 0, BULK = 2, INTERRUPT = 3 };
enum { IDLE, WANTS, RUNS, DONE, FAILED };       /* WANTS: a channel, at the time due */

struct wdev;

struct pipe {
    struct pipe *next;                  /* (interrupt endpoints and streams: the controller's list) */
    struct wdev *dev;
    int addr, type, mps;                /* the endpoint: its address with the direction */
    int pid;                            /* the toggle that comes next */
    int ping;                           /* (a high speed OUT the device was not ready for after: asked first) */
    int interval;                       /* ms between questions (an interrupt endpoint); 0: a stream */
    uint8_t *buf[2];                    /* (a stream: one read into, the other reported) */
    uint64_t bus[2];
    int buf_size, which;
    /* the transfer */
    int state, ch;                      /* ch: -1 none */
    int in, want, done;
    uint64_t at;                        /* its memory */
    int programmed, packets;            /* the piece on the channel */
    int complete;                       /* a split: its start was taken */
    int errors, stalled;
    int64_t due;
};

struct wdev {
    struct usbdev b;
    struct dwc2 *c;
    int address, mps0;
    int tt_hub, tt_port;                /* 0: no split */
    struct pipe ctl;
    struct pipe *ep[32];
};

struct dwc2 {
    struct usbhc h;
    struct vfiodev *d;
    volatile uint32_t *r;
    int channels, streams, irq, timer, dead;
    int port_work;                      /* the root port changed */
    int gone;                           /* what was on it left */
    struct pipe *on[MAX_CH];
    struct pipe *pipes;
    uint8_t *ctl_buf;
    uint64_t ctl_bus;
    uint8_t used[128];
};

static uint32_t rd(struct dwc2 *c, int o) { return c->r[o / 4]; }
static void wr(struct dwc2 *c, int o, uint32_t v) { c->r[o / 4] = v; }

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* a register's bits as they should be, within ms */
static int until(struct dwc2 *c, int o, uint32_t bits, uint32_t is, int ms)
{
    for (int64_t end = now_us() + ms * 1000; (rd(c, o) & bits) != is; )
        if (now_us() > end)
            return -1;
    return 0;
}

/* ---- a piece of a transfer on a channel ---- */

static int periodic(const struct pipe *p) { return p->type == INTERRUPT && !p->dev->tt_hub; }

static void piece(struct dwc2 *c, struct pipe *p, int ch)
{
    struct wdev *u = p->dev;
    int left = p->want - p->done, split = u->tt_hub, n = left, base = HC(ch);
    int most = split ? p->mps : MAX_PACKETS * p->mps < PIECE ? MAX_PACKETS * p->mps : PIECE / p->mps * p->mps;
    if (n > most)
        n = most;
    p->packets = n ? (n + p->mps - 1) / p->mps : 1;
    p->programmed = p->in ? (split && !p->complete ? 0 : p->packets * p->mps) : n;
    /* (a low speed interrupt endpoint behind a hub, and a full speed one: as control, see the top) */
    uint32_t type = (uint32_t)(split && p->type == INTERRUPT ? CONTROL : p->type);
    uint32_t chr = (uint32_t)p->mps | (uint32_t)(p->addr & 15) << 11 | (p->in ? C_IN : 0) |
                   (u->b.speed == 2 ? C_LOW : 0) | type << 18 | 1u << 20 | (uint32_t)u->address << 22;
    if (periodic(p) && !(rd(c, HFNUM) & 1))
        chr |= C_ODD;                   /* (the next frame) */
    wr(c, base + HCINT, ~0u);
    wr(c, base + HCINTMSK, I_HALTED | I_AHB);
    wr(c, base + HCSPLT, !split ? 0 : S_ENABLE | S_ALL | (p->complete ? S_COMPLETE : 0) |
                         (uint32_t)u->tt_hub << 7 | (uint32_t)u->tt_port);
    wr(c, base + HCTSIZ, (uint32_t)p->programmed | (uint32_t)p->packets << 19 | (uint32_t)p->pid << 29 |
                         (p->ping && !p->in && !split ? T_PING : 0));
    wr(c, base + HCDMA, (uint32_t)(p->at + (uint64_t)p->done));
    p->ping = 0;
    p->ch = ch;
    p->state = RUNS;
    c->on[ch] = p;
    __sync_synchronize();               /* (its memory before the channel) */
    wr(c, base + HCCHAR, chr | C_ENABLE);
}

static void begin(struct pipe *p, int in, int pid, uint64_t at, int want, int64_t due)
{
    p->in = in;
    p->pid = pid;
    p->at = at;
    p->want = want;
    p->done = p->errors = p->stalled = p->complete = 0;
    p->due = due;
    p->state = WANTS;
}

/* channel ch halted: what became of its piece */
static void halted(struct dwc2 *c, int ch)
{
    struct pipe *p = c->on[ch];
    uint32_t why = rd(c, HC(ch) + HCINT), left = rd(c, HC(ch) + HCTSIZ);
    wr(c, HC(ch) + HCINT, why);
    if (!p || !(why & (I_HALTED | I_AHB)))
        return;
    c->on[ch] = 0;
    p->ch = -1;
    int split = p->dev->tt_hub, moved;
    if (why & I_AHB) {
        fprintf(stderr, "dwc2: the controller could not reach its memory\n");
        p->state = FAILED;
        c->dead = 1;
        return;
    }
    if (why & (I_STALL | I_BABBLE)) {
        p->stalled = (why & I_STALL) != 0;
        p->state = FAILED;
        return;
    }
    if (split && !p->complete) {        /* a start-split: taken, or not yet */
        p->state = WANTS;
        if (why & I_ACK) {
            p->complete = 1;
            p->errors = 0;
        } else if (why & I_NAK) {
            p->due = now_us() + (p->interval ? p->interval * 1000 : 125);
        } else if (++p->errors >= 3) {
            p->state = FAILED;
        }
        return;
    }
    if (split && !(why & I_DONE) && (why & I_NYET)) {   /* (the hub has no answer yet) */
        p->state = WANTS;
        p->due = now_us() + 125;
        return;
    }
    p->complete = 0;
    /* how far it came (the counters: what is left; never more than was asked) */
    if (p->in)
        moved = (int)T_BYTES(left) <= p->programmed ? p->programmed - (int)T_BYTES(left) : 0;
    else if (why & I_DONE)
        moved = p->programmed;
    else
        moved = (int)T_PACKETS(left) <= p->packets ? (p->packets - (int)T_PACKETS(left)) * p->mps : 0;
    if (moved > p->programmed)
        moved = p->programmed;
    if ((why & I_DONE) || moved) {
        p->pid = (int)T_PID(left) == DATA0 ? DATA0 : DATA1;
        p->errors = 0;
    }
    p->done += moved;
    if (!p->in && p->dev->b.speed == 3 && (why & (I_NYET | I_NAK)))
        p->ping = 1;
    if (why & I_DONE) {
        int short_one = p->in && moved < p->packets * p->mps;
        p->state = p->done >= p->want || short_one ? DONE : WANTS;
        return;
    }
    p->state = WANTS;
    if (why & I_NAK)
        p->due = now_us() + (p->interval ? p->interval * 1000 : 125);
    else if (!(why & I_OVERRUN) && ++p->errors >= 3)
        p->state = FAILED;              /* (no answer three times, or toggles that do not match) */
}

/* the transfer taken back, wherever it is */
static void cancel(struct dwc2 *c, struct pipe *p)
{
    int ch = p->ch;
    if (ch >= 0) {
        uint32_t chr = rd(c, HC(ch) + HCCHAR);
        wr(c, HC(ch) + HCINTMSK, 0);
        if (chr & C_ENABLE) {
            wr(c, HC(ch) + HCCHAR, chr | C_DISABLE | C_ENABLE);
            if (!c->dead && until(c, HC(ch) + HCINT, I_HALTED, I_HALTED, 20) < 0)
                fprintf(stderr, "dwc2: channel %d does not halt\n", ch);
        }
        p->pid = (int)T_PID(rd(c, HC(ch) + HCTSIZ)) == DATA0 ? DATA0 : DATA1;
        wr(c, HC(ch) + HCINT, ~0u);
        c->on[ch] = 0;
    }
    p->ch = -1;
    p->state = IDLE;
}

/* ---- interrupt endpoints and streams ---- */

static void again(struct pipe *p, int64_t due)
{
    begin(p, 1, p->pid, p->bus[p->which], p->buf_size, due);
}

/* those that are done reported and asked again, those that are due given a channel */
static void serve_pipes(struct dwc2 *c)
{
    int64_t now = now_us(), next = 0;
    for (struct pipe *p = c->pipes; p; p = p->next) {
        if (p->state == DONE) {
            uint8_t *b = p->buf[p->which];
            int n = p->done;
            if (!p->interval)
                p->which ^= 1;          /* (the next one read meanwhile) */
            again(p, p->interval ? now + p->interval * 1000 : now);
            for (int ch = 1; !p->interval && ch < c->channels; ch++)
                if (!c->on[ch]) {
                    piece(c, p, ch);
                    break;
                }
            usbhc_report(&p->dev->b, p->addr, b, n);
        }
        if (p->state == WANTS && p->due <= now)
            for (int ch = 1; ch < c->channels; ch++)
                if (!c->on[ch]) {
                    piece(c, p, ch);
                    break;
                }
        if (p->state == WANTS && (!next || p->due < next))
            next = p->due;
    }
    struct itimerspec t;
    memset(&t, 0, sizeof t);
    if (next) {
        int64_t in = next - now < 100 ? 100 : next - now;
        t.it_value.tv_sec = (time_t)(in / 1000000);
        t.it_value.tv_nsec = (long)(in % 1000000) * 1000;
    }
    timerfd_settime(c->timer, 0, &t, 0);
}

/* wait up to ms for something, and handle it */
static int pump(struct dwc2 *c, int ms)
{
    if (c->dead)
        return -1;
    uint64_t n;
    struct pollfd f[2] = { { c->timer, POLLIN, 0 }, { c->irq, POLLIN, 0 } };
    int polled = c->irq < 0;
    poll(f, polled ? 1 : 2, polled && ms > 1 ? 1 : ms);
    for (int i = 0; i < 2; i++)
        if (f[i].revents & POLLIN && read(f[i].fd, &n, 8) != 8)
            return -1;
    uint32_t st = rd(c, GINTSTS);
    if (st == ~0u) {
        fprintf(stderr, "dwc2: the controller is gone\n");
        c->dead = 1;
        return -1;
    }
    if (st & (G_PORT | G_DISCONNECT)) {
        uint32_t v = rd(c, HPRT0);
        if (v & P_CONNECT_CHANGE || st & G_DISCONNECT || !(v & P_CONNECT))
            c->gone = 1;
        wr(c, HPRT0, (v & ~P_WRITTEN) | (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE | P_OVER_CHANGE)));
        wr(c, GINTSTS, G_DISCONNECT);
        c->port_work = 1;
    }
    uint32_t which = rd(c, HAINT);
    for (int ch = 0; ch < c->channels; ch++)
        if (which & 1u << ch)
            halted(c, ch);
    if (c->irq >= 0)
        vfiodev_irq_done(c->d, 0);
    if (!c->dead)
        serve_pipes(c);
    return c->dead ? -1 : 0;
}

/* p's transfer (begun) on channel 0, waited for up to ms: 0, or -1 */
static int transfer(struct dwc2 *c, struct pipe *p, int ms)
{
    int64_t end = now_us() + (int64_t)ms * 1000;
    while (p->state == WANTS || p->state == RUNS) {
        int64_t now = now_us();
        if (now >= end || c->dead || c->gone) {
            cancel(c, p);
            return -1;
        }
        if (p->state == WANTS && p->due <= now)
            piece(c, p, 0);
        int64_t wait = p->state == WANTS ? p->due - now : end - now;
        pump(c, p->state == WANTS ? 0 : (int)(wait / 1000) + 1);
    }
    int ok = p->state == DONE;
    p->state = IDLE;
    return ok ? 0 : -1;
}

/* ---- usb.c's requests ---- */

static int control(struct wdev *u, int type, int req, int value, int index, void *data, int len)
{
    struct dwc2 *c = u->c;
    struct pipe *p = &u->ctl;
    int in = (type & 0x80) != 0, moved = 0;
    if (len < 0 || len > CTL_BUF - 64 - 64 || c->dead || p->state != IDLE || c->on[0])
        return -1;
    uint8_t s[8] = { (uint8_t)type, (uint8_t)req, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index,
                     (uint8_t)(index >> 8), (uint8_t)len, (uint8_t)(len >> 8) };
    memcpy(c->ctl_buf, s, 8);
    p->mps = u->mps0;
    begin(p, 0, SETUP, c->ctl_bus, 8, 0);
    if (transfer(c, p, 1000) < 0)
        return -1;
    if (len) {
        if (!in)
            memcpy(c->ctl_buf + 64, data, (size_t)len);
        begin(p, in, DATA1, c->ctl_bus + 64, len, 0);
        if (transfer(c, p, 1000) < 0)
            return -1;
        moved = p->done < len ? p->done : len;
        if (in)
            memcpy(data, c->ctl_buf + 64, (size_t)moved);
    }
    begin(p, len && in ? 0 : 1, DATA1, c->ctl_bus, 0, 0);       /* the status: nothing, the other way */
    if (transfer(c, p, 1000) < 0)
        return -1;
    return in ? moved : len;
}

static struct pipe **slot(struct wdev *u, int addr) { return &u->ep[(addr & 15) * 2 + (addr & 0x80 ? 1 : 0)]; }

static void pipe_free(struct dwc2 *c, struct pipe *p)
{
    cancel(c, p);
    for (struct pipe **q = &c->pipes; *q; q = &(*q)->next)
        if (*q == p) {
            *q = p->next;
            c->streams -= !p->interval;
            break;
        }
    for (int i = 0; i < 2; i++)
        if (p->buf[i])
            vfiodev_dma_free(c->d, p->buf[i], (size_t)p->buf_size);
    *slot(p->dev, p->addr) = 0;
    free(p);
}

static struct pipe *pipe_new(struct wdev *u, const uint8_t *epd, int type, int size, int bufs)
{
    int mps = (epd[4] | epd[5] << 8) & 0x7FF;
    if ((epd[3] & 3) != type || !mps || mps > 1024 || !(epd[2] & 15) || *slot(u, epd[2]))
        return 0;
    struct pipe *p = calloc(1, sizeof *p);
    if (!p)
        return 0;
    p->dev = u;
    p->addr = epd[2];
    p->type = type;
    p->mps = mps;
    p->ch = -1;
    p->buf_size = (size + mps - 1) / mps * mps;         /* (whole packets: a channel writes no less) */
    *slot(u, p->addr) = p;
    for (int i = 0; i < bufs; i++)
        if (!(p->buf[i] = vfiodev_dma_alloc(u->c->d, (size_t)p->buf_size, 64, 0, &p->bus[i]))) {
            pipe_free(u->c, p);
            return 0;
        }
    return p;
}

static int bulk_open(struct usbdev *b, const uint8_t *epd, const uint8_t *companion)
{
    struct wdev *u = (struct wdev *)b;
    (void)companion;
    struct pipe *p = *slot(u, epd[2]);
    if (p)
        return p->type == BULK && p->interval < 0 ? 0 : -1;
    if (!(p = pipe_new(u, epd, BULK, BULK_BUF, 1)))
        return -1;
    p->interval = -1;                   /* (neither polled nor a stream: moved when asked) */
    return 0;
}

static int bulk(struct usbdev *b, int addr, void *buf, int len, int ms, int *stalled)
{
    struct wdev *u = (struct wdev *)b;
    struct pipe *p = *slot(u, addr);
    int in = (addr & 0x80) != 0;
    *stalled = 0;
    if (!p || p->interval >= 0 || len < 0 || len > BULK_BUF || u->c->dead || p->state != IDLE || u->c->on[0])
        return -1;
    if (!in && len)
        memcpy(p->buf[0], buf, (size_t)len);
    begin(p, in, p->pid, p->bus[0], len, 0);
    p->interval = 0;                    /* (while it goes: a NAK is asked again at once) */
    int r = transfer(u->c, p, ms);
    p->interval = -1;
    if (r < 0) {
        *stalled = p->stalled;
        return -1;
    }
    int n = p->done < len ? p->done : len;
    if (in && n)
        memcpy(buf, p->buf[0], (size_t)n);
    return n;
}

static int clear_halt(struct usbdev *b, int addr)
{
    struct wdev *u = (struct wdev *)b;
    struct pipe *p = *slot(u, addr);
    if (!p || p->state == RUNS)
        return -1;
    p->pid = DATA0;                     /* (the device's becomes that too) */
    p->ping = 0;
    return control(u, 0x02, 1, 0, addr, 0, 0) < 0 ? -1 : 0;
}

static void listen_on(struct dwc2 *c, struct pipe *p)
{
    p->next = c->pipes;
    c->pipes = p;
    again(p, 0);
    serve_pipes(c);
}

static int interrupt_in(struct usbdev *b, const uint8_t *epd)
{
    struct wdev *u = (struct wdev *)b;
    if (!(epd[2] & 0x80))
        return -1;
    if (*slot(u, epd[2]))
        return 0;
    struct pipe *p = pipe_new(u, epd, INTERRUPT, epd[4] | (epd[5] & 7) << 8, 1);
    if (!p)
        return -1;
    int e = epd[6] < 1 ? 1 : epd[6];    /* high speed: 2^(e-1) microframes, else frames */
    p->interval = b->speed != 3 ? e : e < 4 ? 1 : e > 12 ? 256 : 1 << (e - 4);
    listen_on(u->c, p);
    return 0;
}

static int bulk_in_stream(struct usbdev *b, const uint8_t *epd, const uint8_t *companion, int len)
{
    struct wdev *u = (struct wdev *)b;
    (void)companion;
    if (!(epd[2] & 0x80) || len < 1 || len > PIECE || *slot(u, epd[2]) || u->c->streams >= u->c->channels - 2) {
        errno = EBUSY;                  /* (a channel each, and one left for interrupt endpoints) */
        return -1;
    }
    struct pipe *p = pipe_new(u, epd, BULK, len, 2);
    if (!p) {
        errno = ENOMEM;
        return -1;
    }
    u->c->streams++;
    listen_on(u->c, p);
    return 0;
}

static int stream_stop(struct usbdev *b, int addr)
{
    struct wdev *u = (struct wdev *)b;
    struct pipe *p = *slot(u, addr);
    if (!p || p->interval)
        return -1;
    pipe_free(u->c, p);
    return 0;
}

static int u_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return control((struct wdev *)u, type, req, value, index, data, len);
}
static const struct usbdev_ops dev_ops = { u_control, interrupt_in, bulk_open, bulk, clear_halt, bulk_in_stream,
                                           0, 0, stream_stop, 0, 0, 0 };

/* ---- devices ---- */

static void dev_free(struct usbhc *h, struct usbdev *b)
{
    struct dwc2 *c = (struct dwc2 *)h;
    struct wdev *u = (struct wdev *)b;
    usbdev_unlink(b);
    for (int i = 0; i < 32; i++)
        if (u->ep[i])
            pipe_free(c, u->ep[i]);
    cancel(c, &u->ctl);
    if (u->address)
        c->used[u->address] = 0;
    free(u);
}

static void dev_new(struct usbhc *h, struct usbdev *hub, int port, int speed)
{
    struct dwc2 *c = (struct dwc2 *)h;
    struct wdev *u = calloc(1, sizeof *u);
    if (!u)
        return;
    u->b.ops = &dev_ops;
    u->c = c;
    u->ctl.dev = u;
    u->ctl.ch = -1;
    usbdev_link(h, &u->b, hub, port, speed);
    u->mps0 = speed == 3 ? 64 : 8;
    if (speed != 3)                     /* the high speed hub above it, and its port there */
        for (struct usbdev *d = &u->b; d->parent; d = d->parent)
            if (d->parent->speed == 3) {
                u->tt_hub = ((struct wdev *)d->parent)->address;
                u->tt_port = d->port;
                break;
            }
    int a = 1;
    while (a < 128 && c->used[a])
        a++;
    if (a == 128 || control(u, 0x80, 6, 0x100, 0, u->b.dev, 8) < 0 || control(u, 0, 5, a, 0, 0, 0) < 0)
        goto fail;                      /* (the descriptor's start; SET_ADDRESS) */
    c->used[a] = 1;
    u->address = a;
    msleep(2);
    if (u->b.dev[7] == 8 || u->b.dev[7] == 16 || u->b.dev[7] == 32 || u->b.dev[7] == 64)
        u->mps0 = u->b.dev[7];
    if (usbdev_enumerate(&u->b) == 0)
        return;
fail:
    fprintf(stderr, "dwc2: port %d%s: the device did not enumerate\n", port, hub ? " of a hub" : "");
    dev_free(h, &u->b);
}

static void port_set(struct dwc2 *c, uint32_t set, uint32_t clear)
{
    wr(c, HPRT0, (rd(c, HPRT0) & ~P_WRITTEN & ~clear) | set);
}

static void scan_port(struct dwc2 *c)
{
    if (!c->port_work)
        return;
    c->port_work = 0;
    if (c->gone && c->h.root[1])
        dev_free(&c->h, c->h.root[1]);
    c->gone = 0;
    if (!(rd(c, HPRT0) & P_CONNECT) || c->h.root[1])
        return;
    msleep(100);                        /* (the connection debounced) */
    if (!(rd(c, HPRT0) & P_CONNECT))
        return;
    port_set(c, P_RESET, 0);
    msleep(60);
    port_set(c, 0, P_RESET);
    if (until(c, HPRT0, P_ENABLE, P_ENABLE, 100) < 0)
        return;
    uint32_t v = rd(c, HPRT0);
    wr(c, HPRT0, (v & ~P_WRITTEN) | (v & (P_CONNECT_CHANGE | P_ENABLE_CHANGE)));       /* (those are ours) */
    int speed = P_SPEED(v) == 0 ? 3 : P_SPEED(v) == 1 ? 1 : 2;
    wr(c, HFIR, (rd(c, HFIR) & ~0xFFFFu) | (speed == 3 ? 125 * 60 - 1 : 1000 * 60 - 1));     /* a (micro)frame at 60 MHz */
    msleep(20);                         /* reset recovery */
    c->gone = 0;
    dev_new(&c->h, 0, 1, speed);
}

static int run(struct usbhc *h, int ms)
{
    struct dwc2 *c = (struct dwc2 *)h;
    if (pump(c, ms) < 0)
        return -1;
    scan_port(c);
    if (!c->dead)
        usbhc_hubs(h);
    return c->dead ? -1 : 0;
}

static int fd(struct usbhc *h) { return ((struct dwc2 *)h)->irq; }

static int fds(struct usbhc *h, struct pollfd *p, int max)
{
    struct dwc2 *c = (struct dwc2 *)h;
    int n = 0;
    if (n < max)
        p[n++] = (struct pollfd){ c->timer, POLLIN, 0 };
    if (n < max && c->irq >= 0)
        p[n++] = (struct pollfd){ c->irq, POLLIN, 0 };
    return n;
}

static void stop(struct usbhc *h)
{
    struct dwc2 *c = (struct dwc2 *)h;
    if (c->h.root[1])
        dev_free(h, c->h.root[1]);
    wr(c, GINTMSK, 0);
    port_set(c, 0, P_POWER);
    wr(c, GAHBCFG, 0);
    close(c->timer);
    vfiodev_dma_free(c->d, c->ctl_buf, CTL_BUF);
    free(c);
}

static const struct usbhc_ops hc_ops = { "DWC2", run, fd, stop, dev_new, dev_free, fds };

static int core_reset(struct dwc2 *c)
{
    if (until(c, GRSTCTL, RST_IDLE, RST_IDLE, 100) < 0)
        return -1;
    wr(c, GRSTCTL, RST_CORE);
    if (until(c, GRSTCTL, RST_CORE, 0, 100) < 0 || until(c, GRSTCTL, RST_IDLE, RST_IDLE, 100) < 0)
        return -1;
    msleep(1);
    return 0;
}

struct usbhc *dwc2_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    const char *w = "its registers", *kind = vfiodev_compatible(d);
    struct dwc2 *c = calloc(1, sizeof *c);
    uint64_t size;
    if (!c)
        return 0;
    c->h.ops = &hc_ops;
    c->h.cb = ops;
    c->d = d;
    c->irq = c->timer = -1;
    if (!(c->r = vfiodev_bar(d, 0, &size)) || size < 0x1000)
        goto fail;
    w = "not this kind of controller";
    if (rd(c, GSNPSID) >> 16 != 0x4F54) /* "OT", and its release */
        goto fail;
    w = "it has no DMA of its own";
    if ((rd(c, GHWCFG2) >> 3 & 3) != 2)
        goto fail;
    c->channels = (int)(rd(c, GHWCFG2) >> 14 & 15) + 1;
    w = "too few channels";
    if (c->channels < 3)
        goto fail;
    w = "DMA memory";
    if (!(c->ctl_buf = vfiodev_dma_alloc(d, CTL_BUF, 64, 0, &c->ctl_bus)))
        goto fail;
    w = "a timer";
    if ((c->timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)) < 0)
        goto fail;
    w = "reset";
    wr(c, GAHBCFG, 0);
    wr(c, GINTMSK, 0);
    wr(c, PCGCTL, 0);                   /* (its clocks on) */
    if (core_reset(c) < 0)
        goto fail;
    /* the chip's own transceiver, 8 bits at 60 MHz: chosen, then reset once more; and a host whatever the cable says */
    wr(c, GUSBCFG, (rd(c, GUSBCFG) & ~(USB_PHYIF16 | USB_ULPI)));
    if (core_reset(c) < 0)
        goto fail;
    wr(c, GUSBCFG, rd(c, GUSBCFG) | USB_FORCE_HOST);
    msleep(50);
    w = "it does not become a host";
    if (until(c, GINTSTS, G_HOST_MODE, G_HOST_MODE, 100) < 0)
        goto fail;
    wr(c, PCGCTL, 0);
    wr(c, HCFG, 0);
    uint32_t depth = rd(c, GHWCFG3) >> 16, rx = 774, once = 256, often = 512;   /* its FIFOs, in words */
    if (depth < rx + once + often)
        rx = depth / 2, once = often = depth / 4;
    wr(c, GRXFSIZ, rx);
    wr(c, GNPTXFSIZ, once << 16 | rx);
    wr(c, HPTXFSIZ, often << 16 | (rx + once));
    w = "its FIFOs";
    wr(c, GRSTCTL, RST_TXFIFO | RST_ALL_TX);
    if (until(c, GRSTCTL, RST_TXFIFO, 0, 10) < 0)
        goto fail;
    wr(c, GRSTCTL, RST_RXFIFO);
    if (until(c, GRSTCTL, RST_RXFIFO, 0, 10) < 0)
        goto fail;
    for (int ch = 0; ch < c->channels; ch++) {
        wr(c, HC(ch) + HCINTMSK, 0);
        wr(c, HC(ch) + HCINT, ~0u);
    }
    wr(c, GINTSTS, ~0u);
    c->irq = vfiodev_irq(d, 0);         /* (else: polling) */
    wr(c, HAINTMSK, (1u << c->channels) - 1);
    wr(c, GAHBCFG, AHB_DMA | AHB_INTERRUPTS | (!strncmp(kind, "brcm,", 5) ? AHB_BCM_WAIT : AHB_INCR4));
    port_set(c, P_POWER, 0);
    msleep(20);
    wr(c, GINTMSK, G_PORT | G_CHANNELS | G_DISCONNECT);
    c->port_work = 1;                   /* (looked at once) */
    return &c->h;
fail:
    if (why)
        *why = w;
    if (c->timer >= 0)
        close(c->timer);
    free(c);
    errno = EIO;
    return 0;
}
