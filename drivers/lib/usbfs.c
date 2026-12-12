/* usbfs: a "controller" that is the kernel's usbfs (/dev/bus/usb), for the
   class drivers above usb.h when another process drives the controller
   (rumpusb, route B: ticket 0089). Each device node is one usbdev: its
   descriptors read from the node, its transfers usbdevfs ioctls, the
   interfaces it uses claimed (so a libusb program keeps the rest: an SDR
   stick nobody here drives stays free). Hubs are the controller's own
   business there and are left out. Devices come and go: /dev/bus/usb is
   looked at again every second, and a node that answers ENODEV is gone.
   Each device's file is waited on (POLLOUT: a URB done; POLLHUP: gone)
   through usbhc_fds. Linux's usbfs works the same: this runs there too. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <linux/usbdevice_fs.h>
#include "usbhc.h"
#include "usbfs.h"

#define MAX_DEVS 32                     /* (slots 1..MAX_DEVS: usbdev's port) */
#define MAX_URBS 16                     /* interrupt and streaming URBs a device keeps queued */
#define SCAN_MS 1000

struct ufs_urb {
    struct ufs_dev *d;
    int len;
    int pk;                             /* iso: each packet's size (OUT: the most) */
    usb_iso_fill fill;                  /* iso OUT: what fills it before each submit */
    void *fill_arg;
    uint8_t *buf;
    struct usbdevfs_urb urb;            /* (last: an iso one's packets after it) */
};

struct ufs_dev {
    struct usbdev u;                    /* (first: usb.c's) */
    int fd, bus, num;
    uint32_t claimed;                   /* interfaces claimed (bit n: interface n) */
    struct ufs_urb *urbs[MAX_URBS];
    int nurbs, gone;
    long iso_errors;
};

struct ufs_hc {
    struct usbhc h;                     /* (first: usb.c's) */
    char root[64];
    struct ufs_dev *dev[MAX_DEVS + 1];
    uint64_t skip[64];                  /* bus * 1000 + num of nodes not ours to take (hubs, failures) */
    int nskip;
    uint64_t next_scan;
};

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* the interface an endpoint (its address) belongs to, in the configuration; -1 if none */
static int iface_of_ep(struct usbdev *u, int addr)
{
    int iface = -1;
    for (int i = 0; i + 2 <= u->config_len && u->config[i] >= 2; i += u->config[i]) {
        const uint8_t *d = u->config + i;
        if (d[1] == 4 && d[0] >= 3)
            iface = d[2];
        else if (d[1] == 5 && d[0] >= 3 && d[2] == addr)
            return iface;
    }
    return -1;
}

static int claim(struct ufs_dev *d, int iface)
{
    if (iface < 0 || iface > 31)
        return -1;
    if (d->claimed & (1u << iface))
        return 0;
    unsigned int n = (unsigned int)iface;
    if (ioctl(d->fd, USBDEVFS_CLAIMINTERFACE, &n) < 0)
        return -1;                      /* (EBUSY: a libusb program has it) */
    d->claimed |= 1u << iface;
    return 0;
}

static int ufs_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    struct ufs_dev *d = (struct ufs_dev *)u;
    if ((type & 0x1F) == 1)             /* to an interface: Linux's usbfs wants it claimed */
        claim(d, index & 0xFF);
    else if ((type & 0x1F) == 2)        /* to an endpoint: its interface */
        claim(d, iface_of_ep(u, index & 0xFF));
    struct usbdevfs_ctrltransfer c;
    memset(&c, 0, sizeof c);
    c.bRequestType = (uint8_t)type;
    c.bRequest = (uint8_t)req;
    c.wValue = (uint16_t)value;
    c.wIndex = (uint16_t)index;
    c.wLength = (uint16_t)len;
    c.timeout = 5000;
    c.data = data;
    int r = ioctl(d->fd, USBDEVFS_CONTROL, &c);
    if (r < 0 && errno == ENODEV)
        d->gone = 1;
    return r < 0 ? -1 : r;
}

static int submit(struct ufs_urb *q)
{
    q->urb.status = 0;
    q->urb.actual_length = 0;
    int total = q->len;
    if (q->fill) {                      /* iso OUT: its packets made now */
        int lens[128];
        int n = q->urb.number_of_packets;
        q->fill(q->fill_arg, q->buf, lens, n, q->pk);
        total = 0;
        for (int i = 0; i < n; i++) {
            int l = lens[i] < 0 ? 0 : lens[i] > q->pk ? q->pk : lens[i];
            q->urb.iso_frame_desc[i].length = (unsigned)l;
            total += l;
        }
    } else {
        for (int i = 0; i < q->urb.number_of_packets; i++)
            q->urb.iso_frame_desc[i].length = (unsigned)q->pk;
    }
    for (int i = 0; i < q->urb.number_of_packets; i++) {
        q->urb.iso_frame_desc[i].actual_length = 0;
        q->urb.iso_frame_desc[i].status = 0;
    }
    q->urb.buffer = q->buf;
    q->urb.buffer_length = total;
    q->urb.usercontext = q;
    return ioctl(q->d->fd, USBDEVFS_SUBMITURB, &q->urb);
}

/* n URBs of len bytes on endpoint ep (type: USBDEVFS_URB_TYPE_*), kept
   queued; iso: npk packets of len bytes each (OUT: at most, fill makes them) */
static int queue_fill(struct ufs_dev *d, int type, int ep, int len, int n, int npk, usb_iso_fill fill, void *arg);
static int queue(struct ufs_dev *d, int type, int ep, int len, int n, int npk)
{
    return queue_fill(d, type, ep, len, n, npk, 0, 0);
}
static int queue_fill(struct ufs_dev *d, int type, int ep, int len, int n, int npk, usb_iso_fill fill, void *arg)
{
    if (claim(d, iface_of_ep(&d->u, ep)) < 0)
        return -1;
    for (int i = 0; i < n; i++) {
        if (d->nurbs >= MAX_URBS)
            return -1;
        size_t extra = (size_t)npk * sizeof(struct usbdevfs_iso_packet_desc);
        int total = npk ? len * npk : len;
        struct ufs_urb *q = calloc(1, sizeof *q + extra);
        uint8_t *b = q ? malloc((size_t)total) : 0;
        if (!b) {
            free(q);
            return -1;
        }
        q->d = d;
        q->buf = b;
        q->len = total;
        q->pk = len;
        q->fill = fill;
        q->fill_arg = arg;
        q->urb.type = (unsigned char)type;
        q->urb.endpoint = (unsigned char)ep;
        if (npk) {
            q->urb.number_of_packets = npk;
            q->urb.flags = USBDEVFS_URB_ISO_ASAP;
        }
        if (submit(q) < 0) {
            free(b);
            free(q);
            return -1;
        }
        d->urbs[d->nurbs++] = q;
    }
    return 0;
}

static int ufs_interrupt_in(struct usbdev *u, const uint8_t *ep)
{
    int mps = (ep[4] | ep[5] << 8) & 0x7FF;
    int mult = 1 + ((ep[5] >> 3) & 3);
    return queue((struct ufs_dev *)u, USBDEVFS_URB_TYPE_INTERRUPT, ep[2], (mps ? mps : 8) * mult, 1, 0);
}

static int ufs_bulk_open(struct usbdev *u, const uint8_t *ep, const uint8_t *companion)
{
    (void)companion;
    return claim((struct ufs_dev *)u, iface_of_ep(u, ep[2]));
}

static int ufs_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    struct ufs_dev *d = (struct ufs_dev *)u;
    struct usbdevfs_bulktransfer b;
    memset(&b, 0, sizeof b);
    b.ep = (unsigned int)addr;
    b.len = (unsigned int)len;
    b.timeout = (unsigned int)ms;
    b.data = buf;
    int r = ioctl(d->fd, USBDEVFS_BULK, &b);
    if (stalled)
        *stalled = r < 0 && errno == EPIPE;
    if (r < 0 && errno == ENODEV)
        d->gone = 1;
    return r < 0 ? -1 : r;
}

static int ufs_clear_halt(struct usbdev *u, int addr)
{
    unsigned int ep = (unsigned int)addr;
    return ioctl(((struct ufs_dev *)u)->fd, USBDEVFS_CLEAR_HALT, &ep) < 0 ? -1 : 0;
}

static int ufs_bulk_in_stream(struct usbdev *u, const uint8_t *ep, const uint8_t *companion, int len)
{
    (void)companion;
    return queue((struct ufs_dev *)u, USBDEVFS_URB_TYPE_BULK, ep[2], len, 4, 0);
}

static int ufs_set_interface(struct usbdev *u, int ifno, int alt)
{
    struct ufs_dev *d = (struct ufs_dev *)u;
    if (claim(d, ifno) < 0)
        return -1;
    struct usbdevfs_setinterface si = { (unsigned)ifno, (unsigned)alt };
    int r = ioctl(d->fd, USBDEVFS_SETINTERFACE, &si);
    if (r < 0 && errno == ENODEV)
        d->gone = 1;
    return r < 0 ? -1 : 0;
}

/* (the endpoint's descriptor as the interface's current setting has it:
   usbfs checks the URB against the setting in use) */
static int ufs_iso_in_stream(struct usbdev *u, const uint8_t *ep, int npk, int nurbs)
{
    int mps = (ep[4] | ep[5] << 8) & 0x7FF;
    int mult = 1 + ((ep[5] >> 3) & 3);
    if (!mps || npk < 1 || npk > 128 || nurbs < 1) {
        errno = EINVAL;
        return -1;
    }
    return queue((struct ufs_dev *)u, USBDEVFS_URB_TYPE_ISO, ep[2], mps * mult, nurbs, npk);
}

static int ufs_iso_out_stream(struct usbdev *u, const uint8_t *ep, int npk, int nurbs, usb_iso_fill fill, void *arg)
{
    int mps = (ep[4] | ep[5] << 8) & 0x7FF;
    int mult = 1 + ((ep[5] >> 3) & 3);
    if (!mps || npk < 1 || npk > 128 || nurbs < 1 || !fill || (ep[2] & 0x80)) {
        errno = EINVAL;
        return -1;
    }
    return queue_fill((struct ufs_dev *)u, USBDEVFS_URB_TYPE_ISO, ep[2], mps * mult, nurbs, npk, fill, arg);
}

static long ufs_iso_errors(struct usbdev *u)
{
    return ((struct ufs_dev *)u)->iso_errors;
}

static void handle(struct ufs_dev *d, struct ufs_urb *q, struct usbdevfs_urb *r);

static int ufs_stream_stop(struct usbdev *u, int addr)
{
    struct ufs_dev *d = (struct ufs_dev *)u;
    int mine = 0;
    for (int i = 0; i < d->nurbs; i++)
        if (d->urbs[i]->urb.endpoint == addr) {
            ioctl(d->fd, USBDEVFS_DISCARDURB, &d->urbs[i]->urb);
            d->urbs[i]->d = 0;          /* (stopping: not submitted again) */
            mine++;
        }
    /* back they come (the others handled as ever meanwhile) */
    for (int tries = 0; mine > 0 && tries < 400; ) {
        struct usbdevfs_urb *r = 0;
        if (ioctl(d->fd, USBDEVFS_REAPURBNDELAY, &r) == 0 && r) {
            struct ufs_urb *q = r->usercontext;
            if (q && !q->d)
                mine--;
            else if (q)
                handle(d, q, r);
            continue;
        }
        if (errno == ENODEV || errno == EBADF) {
            d->gone = 1;
            break;
        }
        usleep(2500);
        tries++;
    }
    for (int i = 0; i < d->nurbs;)
        if (!d->urbs[i]->d) {
            free(d->urbs[i]->buf);
            free(d->urbs[i]);
            d->urbs[i] = d->urbs[--d->nurbs];
        } else {
            i++;
        }
    return mine ? -1 : 0;
}

static int ufs_kernel_fd(struct usbdev *u)
{
    return ((struct ufs_dev *)u)->fd;
}

static const struct usbdev_ops dev_ops = {
    ufs_control, ufs_interrupt_in, ufs_bulk_open, ufs_bulk, ufs_clear_halt, ufs_bulk_in_stream,
    ufs_set_interface, ufs_iso_in_stream, ufs_stream_stop, ufs_iso_errors, ufs_iso_out_stream,
    ufs_kernel_fd,
};

/* its URBs given back (none in flight), its interfaces released, closed, freed */
static void dev_free(struct usbhc *h, struct usbdev *u)
{
    struct ufs_hc *x = (struct ufs_hc *)h;
    struct ufs_dev *d = (struct ufs_dev *)u;
    if (u->config)
        usbdev_unlink(u);               /* (the class driver's detach) */
    for (int i = 0; i < d->nurbs; i++)
        ioctl(d->fd, USBDEVFS_DISCARDURB, &d->urbs[i]->urb);
    /* wait for them to come back before their buffers go (a gone device's: at once) */
    for (int left = d->nurbs, tries = 0; left > 0 && tries < 200; tries++) {
        struct usbdevfs_urb *r = 0;
        if (ioctl(d->fd, USBDEVFS_REAPURBNDELAY, &r) == 0 && r) {
            left--;
            continue;
        }
        if (errno == ENODEV || errno == EBADF)
            break;
        usleep(5000);
    }
    for (int i = 0; i < 32; i++)
        if (d->claimed & (1u << i)) {
            unsigned int n = (unsigned int)i;
            ioctl(d->fd, USBDEVFS_RELEASEINTERFACE, &n);
        }
    close(d->fd);
    for (int i = 0; i < d->nurbs; i++) {
        free(d->urbs[i]->buf);
        free(d->urbs[i]);
    }
    if (x->dev[u->port] == d)
        x->dev[u->port] = 0;
    free(d);
}

static void dev_new(struct usbhc *h, struct usbdev *hub, int port, int speed)
{
    (void)h; (void)hub; (void)port; (void)speed;    /* (hubs are the other side's) */
}

static int skipped(struct ufs_hc *x, uint64_t key)
{
    for (int i = 0; i < x->nskip; i++)
        if (x->skip[i] == key)
            return 1;
    return 0;
}

static void skip(struct ufs_hc *x, uint64_t key)
{
    if (x->nskip < 64)
        x->skip[x->nskip++] = key;
}

/* the configuration in use (sysfs bConfigurationValue), for bus-num; 0 if not known */
static int active_config(int bus, int num)
{
    DIR *s = opendir("/sys/bus/usb/devices");
    struct dirent *e;
    int cfg = 0;
    while (s && (e = readdir(s))) {
        char p[300], v[16];
        int b = -1, n = -1;
        const char *what[3] = { "busnum", "devnum", "bConfigurationValue" };
        int got[3] = { -1, -1, -1 };
        if (e->d_name[0] == '.' || strchr(e->d_name, ':'))
            continue;                   /* (an interface's entry) */
        for (int k = 0; k < 3; k++) {
            snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/%s", e->d_name, what[k]);
            int fd = open(p, O_RDONLY);
            if (fd < 0)
                continue;
            ssize_t r = read(fd, v, sizeof v - 1);
            close(fd);
            if (r > 0) {
                v[r] = 0;
                got[k] = atoi(v);
            }
        }
        b = got[0];
        n = got[1];
        if (b == bus && n == num) {
            cfg = got[2] > 0 ? got[2] : 0;
            break;
        }
    }
    if (s)
        closedir(s);
    return cfg;
}

static void add(struct ufs_hc *x, int bus, int num)
{
    uint64_t key = (uint64_t)bus * 1000 + (uint64_t)num;
    int slot = 0;
    for (int i = 1; i <= MAX_DEVS; i++) {
        if (x->dev[i] && x->dev[i]->bus == bus && x->dev[i]->num == num)
            return;                     /* (known) */
        if (!x->dev[i] && !slot)
            slot = i;
    }
    if (!slot || skipped(x, key))
        return;
    char path[96];
    snprintf(path, sizeof path, "%s/%03d/%03d", x->root, bus, num);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        skip(x, key);
        return;
    }
    uint8_t desc[4096];
    ssize_t n = read(fd, desc, sizeof desc);
    if (n < 18 || desc[1] != 1 || desc[4] == 9) {     /* (a hub: the controller's side) */
        close(fd);
        skip(x, key);
        return;
    }
    /* the configuration in use; the first one if none is set yet (nobody uses it then) */
    int want = active_config(bus, num), off = 18, len = 0;
    const uint8_t *cfg = 0;
    while (off + 4 <= n && desc[off + 1] == 2) {
        int tl = desc[off + 2] | desc[off + 3] << 8;
        if (tl < 9 || off + tl > n)
            break;
        if (!cfg || (want && desc[off + 5] == want)) {
            cfg = desc + off;
            len = tl;
        }
        off += tl;
    }
    if (!cfg) {
        close(fd);
        skip(x, key);
        return;
    }
    if (!want) {
        unsigned int c = cfg[5];
        ioctl(fd, USBDEVFS_SETCONFIGURATION, &c);
    }
    struct ufs_dev *d = calloc(1, sizeof *d);
    uint8_t *c = d ? malloc((size_t)len) : 0;
    if (!c) {
        free(d);
        close(fd);
        return;
    }
    memcpy(c, cfg, (size_t)len);
    d->fd = fd;
    d->bus = bus;
    d->num = num;
    d->u.ops = &dev_ops;
    memcpy(d->u.dev, desc, 18);
    d->u.config = c;
    d->u.config_len = len;
    int sp = ioctl(fd, USBDEVFS_GET_SPEED, 0);  /* Linux's enum: 1 low, 2 full, 3 high, 5+ super */
    int speed = sp == 1 ? 2 : sp == 3 ? 3 : sp >= 5 ? 4 : 1;
    x->dev[slot] = d;
    usbdev_link(&x->h, &d->u, 0, slot, speed);
    if (x->h.cb->attach)
        x->h.cb->attach(&x->h, &d->u);
}

static void scan(struct ufs_hc *x)
{
    DIR *b = opendir(x->root);
    struct dirent *e;
    while (b && (e = readdir(b))) {
        int bus = atoi(e->d_name);
        if (bus <= 0)
            continue;
        char p[384];
        snprintf(p, sizeof p, "%s/%s", x->root, e->d_name);
        DIR *dd = opendir(p);
        struct dirent *f;
        while (dd && (f = readdir(dd))) {
            int num = atoi(f->d_name);
            if (num > 0)
                add(x, bus, num);
        }
        if (dd)
            closedir(dd);
    }
    if (b)
        closedir(b);
}

/* one URB back: its data handed up (an iso one's packet by packet), queued again */
static void handle(struct ufs_dev *d, struct ufs_urb *q, struct usbdevfs_urb *r)
{
    if (r->status == -ENODEV || r->status == -ESHUTDOWN) {
        d->gone = 1;
        return;
    }
    if (q->urb.type == USBDEVFS_URB_TYPE_ISO && q->fill) {     /* OUT: sent; counted */
        for (int i = 0; i < r->number_of_packets; i++)
            if (r->iso_frame_desc[i].status)
                d->iso_errors++;
    } else if (q->urb.type == USBDEVFS_URB_TYPE_ISO) {
        uint8_t *p = q->buf;
        for (int i = 0; i < r->number_of_packets; i++, p += q->pk) {
            struct usbdevfs_iso_packet_desc *f = &r->iso_frame_desc[i];
            if (f->status)
                d->iso_errors++;
            else if (f->actual_length > 0)
                usbhc_report(&d->u, q->urb.endpoint, p, (int)f->actual_length);
        }
    } else if (r->status == 0 && r->actual_length > 0) {
        usbhc_report(&d->u, q->urb.endpoint, q->buf, r->actual_length);
    }
    if (r->status == -EPIPE && q->urb.type != USBDEVFS_URB_TYPE_ISO)
        ufs_clear_halt(&d->u, q->urb.endpoint);
    if (!d->gone && submit(q) < 0 && errno == ENODEV)
        d->gone = 1;
}

/* what came back */
static void reap(struct ufs_dev *d)
{
    for (int k = 0; k < 64 && !d->gone; k++) {
        struct usbdevfs_urb *r = 0;
        if (ioctl(d->fd, USBDEVFS_REAPURBNDELAY, &r) < 0) {
            if (errno == ENODEV || errno == ESHUTDOWN)
                d->gone = 1;
            return;                     /* (EAGAIN: none left) */
        }
        struct ufs_urb *q = r ? r->usercontext : 0;
        if (q && q->d)
            handle(d, q, r);
    }
}

static int run(struct usbhc *h, int ms)
{
    struct ufs_hc *x = (struct ufs_hc *)h;
    (void)ms;                           /* (the caller waits: usbhc_fds) */
    for (int i = 1; i <= MAX_DEVS; i++)
        if (x->dev[i])
            reap(x->dev[i]);
    for (int i = 1; i <= MAX_DEVS; i++)
        if (x->dev[i] && x->dev[i]->gone)
            dev_free(h, &x->dev[i]->u);
    uint64_t t = now_ms();
    if (t >= x->next_scan) {
        x->next_scan = t + SCAN_MS;
        scan(x);
    }
    return 0;
}

static int fd_none(struct usbhc *h)
{
    (void)h;
    return -1;
}

static int fds(struct usbhc *h, struct pollfd *p, int max)
{
    struct ufs_hc *x = (struct ufs_hc *)h;
    int n = 0;
    for (int i = 1; i <= MAX_DEVS && n < max; i++)
        if (x->dev[i]) {
            p[n].fd = x->dev[i]->fd;
            p[n].events = POLLOUT;
            p[n].revents = 0;
            n++;
        }
    return n;
}

static void stop(struct usbhc *h)
{
    struct ufs_hc *x = (struct ufs_hc *)h;
    for (int i = 1; i <= MAX_DEVS; i++)
        if (x->dev[i])
            dev_free(h, &x->dev[i]->u);
}

static const struct usbhc_ops hc_ops = { "usbfs", run, fd_none, stop, dev_new, dev_free, fds };

struct usbhc *usbfs_open(const char *root, const struct usb_ops *ops, const char **why)
{
    struct ufs_hc *x = calloc(1, sizeof *x);
    if (!x) {
        if (why)
            *why = "out of memory";
        return 0;
    }
    snprintf(x->root, sizeof x->root, "%s", root ? root : "/dev/bus/usb");
    x->h.ops = &hc_ops;
    x->h.cb = ops;
    scan(x);
    x->next_scan = now_ms() + SCAN_MS;
    return &x->h;
}
