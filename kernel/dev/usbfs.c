/* Rainyday: Linux's usbfs (/dev/bus/usb/BBB/DDD), its devices served by a
   process (the unit CONFIG_USBFS; ticket 0080, route B). The USB stack is
   rumpusb (drivers/rumpusb: NetBSD's, in a process that has the
   controller through the device gate); it opens /dev/usb-host, tells of
   each device (ADD, with its descriptors; REMOVE) and does what the
   kernel asks. include/uapi/rainyday/rpusb.h has the messages, one a
   read() or write(). Programs see Linux's usbfs: libusb's Linux backend
   unchanged (it lists devices from sysfs, fs/sysfs.c's bus/usb/devices,
   and does everything else through the node).

   What rumpusb can reach of a program: nothing. Its transfers' data is
   copied by the kernel, out of the program's buffer at submission, into it
   when the program reaps the transfer (as Linux's usbfs does).

   A device's node opened the first time opens it in rumpusb (one opener
   there: a device a libusb client of rumpusb's socket has is busy here);
   its last close lets it go there (what is in flight ends). Synchronous
   requests wait for their answer (a signal ends the wait: EINTR, the
   answer dropped when it comes); transfers do not (SUBMITURB: rumpusb's
   COMPLETE puts it on its file's list for REAPURB, and poll says
   POLLOUT). A device gone (REMOVE, or rumpusb's going): its node and
   directory removed, what was in flight done with ENODEV and reapable,
   every call after that ENODEV, poll POLLERR | POLLHUP.

   Not offered: streams, signals on completion (signr ignored).
   DISCARDURB ends that URB alone (rumpusb aborts the pipe and sends the
   others again: NetBSD cannot abort one transfer).

   Under the big kernel lock, as the rest; a sleep gives it up, so every
   state is looked at again after one. */
#include <stdint.h>
#include <rainyday/rpusb.h>             /* (include/uapi: shared with rumpusb) */
#include "usbfs.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../uaccess.h"

#ifndef O_NONBLOCK
#define O_NONBLOCK 04000
#endif
#define POLLWRNORM 0x100

#define NDEV      64                    /* devices at once (each a minor) */
#define NBUS      32                    /* buses (busnum 1..NBUS), every host's together */
#define MAXCTL    4096                  /* a CONTROL ioctl's data */

/* usbfs's ioctls: 'U', by number (sizes differ between ABIs; the
   arguments below are x86-64's) */
enum {
    U_CONTROL = 0, U_BULK = 2, U_RESETEP = 3, U_SETINTERFACE = 4, U_SETCONFIGURATION = 5,
    U_GETDRIVER = 8, U_SUBMITURB = 10, U_DISCARDURB = 11, U_REAPURB = 12, U_REAPURBNDELAY = 13,
    U_CLAIMINTERFACE = 15, U_RELEASEINTERFACE = 16, U_CONNECTINFO = 17, U_IOCTL = 18,
    U_RESET = 20, U_CLEAR_HALT = 21, U_DISCONNECT = 22, U_CONNECT = 23,
    U_GET_CAPABILITIES = 26, U_DISCONNECT_CLAIM = 27, U_GET_SPEED = 31, U_CONNINFO_EX = 32,
};
#define CAP_ZERO_PACKET          0x01
#define CAP_NO_PACKET_SIZE_LIM   0x04
#define CAP_REAP_AFTER_DISCONNECT 0x10
#define CAP_CONNINFO_EX          0x80

/* struct usbdevfs_urb (x86-64): where its fields are */
#define URB_SIZE        56
#define URB_TYPE        0               /* u8: ISO 0, INTERRUPT 1, CONTROL 2, BULK 3 */
#define URB_ENDPOINT    1
#define URB_STATUS      4
#define URB_FLAGS       8
#define URB_BUFFER      16
#define URB_BUFLEN      24
#define URB_ACTUAL      28
#define URB_START_FRAME 32
#define URB_NPACKETS    36
#define URB_ERRORS      40
#define ISO_DESC        12              /* struct usbdevfs_iso_packet_desc: length, actual_length, status */
#define URB_SHORT_NOT_OK 0x01
#define URB_ZERO_PACKET  0x40

struct usb_host;
struct usb_client;

struct usbdev {
    int used;
    struct usb_host *h;
    uint32_t hid;                       /* rumpusb's id for it */
    int busnum, devnum, minor;
    uint8_t speed;                      /* rpusb's (NetBSD's): 1 low, 2 full, 3 high, 4 super, 5 super+ */
    uint8_t config;
    uint8_t port;
    unsigned char *desc;                /* the device descriptor, then every configuration's */
    uint32_t desclen;
    char name[24];                      /* sysfs: BUS-PORT */
    char node[24];                      /* bus/usb/BBB/DDD */
    char str[3][128];                   /* its manufacturer, product, serial ("": none) */
    int opens;                          /* its files */
    int host_open;                      /* opened in rumpusb */
    int gone;
    struct usb_client *clients;
};

/* a message for rumpusb: queued until read; a request (want) waits for
   its answer, matched by tag */
#define M_QUEUED 0
#define M_OPEN   1                      /* read by rumpusb, not yet answered */
#define M_DONE   2
struct hmsg {
    struct hmsg *next;
    struct rpusb_hdr h;
    void *data;                         /* h.len bytes */
    int want;                           /* an answer is waited for */
    int state;
    int abandoned;                      /* its caller stopped waiting: freed when answered */
    int32_t status;
    uint32_t a0;
};

/* a transfer in rumpusb */
struct kurb {
    struct kurb *next;                  /* the host's in-flight list, then its file's done list */
    struct usbdev *d;
    struct usb_client *c;               /* 0: its file closed (freed when it ends) */
    uint64_t tag;
    uint64_t uurb, ubuf;                /* the program's urb and buffer (0 for a synchronous ioctl's) */
    int ltype;                          /* usbfs's type */
    uint8_t ep, in;
    uint32_t len;                       /* the data's (a control transfer's: after its setup) */
    uint32_t niso;
    uint32_t *isolen;                   /* asked; then [niso..2*niso): moved, [2niso..3niso): status */
    int32_t status;
    uint32_t actual;
    unsigned char *data;                /* IN: what came (len bytes, iso: packets where asked) */
    uint32_t datalen;
    int sync;                           /* a CONTROL or BULK ioctl waits for it */
    int done;
};

struct usb_client {
    struct usb_client *next;
    struct usbdev *d;
    uint32_t claimed;                   /* interfaces 0..31 */
    struct kurb *done, **dtail;
};

struct usb_host {
    int refs;                           /* its file, and every device of it */
    int dead;
    uint64_t next_tag;
    struct hmsg *queue, **qtail;
    struct hmsg *open;                  /* read, answer awaited */
    struct kurb *inflight;
    int bus[NBUS];                      /* its controllers' units -> busnum (0: none); index: unit */
};

static struct usbdev devs[NDEV];
static int bus_used[NBUS + 1];          /* busnum taken */

static void host_put(struct usb_host *h)
{
    if (--h->refs == 0)
        kfree(h);
}

static void msg_free(struct hmsg *m)
{
    kfree(m->data);
    kfree(m);
}

static void kurb_free(struct kurb *k)
{
    kfree(k->isolen);
    kfree(k->data);
    kfree(k);
}

/* ---- messages to rumpusb ---------------------------------------------- */

static struct hmsg *msg_new(struct usbdev *d, uint32_t op, uint32_t len)
{
    struct hmsg *m = kzalloc(sizeof *m);
    if (!m)
        return 0;
    if (len && !(m->data = kmalloc(len))) {
        kfree(m);
        return 0;
    }
    m->h.magic = RPUSB_MAGIC;
    m->h.op = op;
    m->h.len = len;
    m->h.arg[5] = d->hid;
    return m;
}

static void enqueue(struct usb_host *h, struct hmsg *m)
{
    m->state = M_QUEUED;
    m->next = 0;
    *h->qtail = m;
    h->qtail = &m->next;
    wakeup(h);
    poll_wake_key(h);                   /* (usbhost_poll's key) */
}

static void unqueue(struct usb_host *h, struct hmsg *m)
{
    for (struct hmsg **pp = &h->queue; *pp; pp = &(*pp)->next)
        if (*pp == m) {
            *pp = m->next;
            if (h->qtail == &m->next)
                h->qtail = pp;
            return;
        }
}

/* a request and its answer: status (rpusb's) as -errno; *a0 */
static long hcall(struct usbdev *d, uint32_t op, uint32_t a0, uint32_t a1, uint32_t *ra0)
{
    struct usb_host *h = d->h;
    if (d->gone || h->dead)
        return -ENODEV;
    struct hmsg *m = msg_new(d, op, 0);
    if (!m)
        return -ENOMEM;
    m->h.tag = ++h->next_tag;
    m->h.arg[0] = a0;
    m->h.arg[1] = a1;
    m->want = 1;
    enqueue(h, m);
    while (m->state != M_DONE) {
        if (sleep_on(m) < 0 && m->state != M_DONE) {
            if (m->state == M_QUEUED) {
                unqueue(h, m);
                msg_free(m);
            } else {
                m->abandoned = 1;       /* (its answer frees it) */
            }
            return -EINTR;
        }
    }
    long r;
    switch (m->status) {
    case 0: r = 0; break;
    case RPUSB_E_INVAL: r = -EINVAL; break;
    case RPUSB_E_NODEV: r = -ENODEV; break;
    case RPUSB_E_NOTFOUND: r = -ENOENT; break;
    case RPUSB_E_BUSY: r = -EBUSY; break;
    case RPUSB_E_TIMEOUT: r = -ETIMEDOUT; break;
    case RPUSB_E_PIPE: r = -EPIPE; break;
    case RPUSB_E_NOMEM: r = -ENOMEM; break;
    default: r = -EIO;
    }
    if (ra0)
        *ra0 = m->a0;
    msg_free(m);
    return r;
}

/* a message nobody waits for (CLOSE, CANCEL) */
static void hsend(struct usbdev *d, uint32_t op, uint32_t a1)
{
    if (d->gone || d->h->dead)
        return;
    struct hmsg *m = msg_new(d, op, 0);
    if (!m)
        return;
    m->h.arg[1] = a1;
    enqueue(d->h, m);
}

/* ---- devices ----------------------------------------------------------- */

static struct usbdev *dev_of_minor(uint32_t minor)
{
    return minor < NDEV && devs[minor].used ? &devs[minor] : 0;
}

static void put3(char *s, int v)
{
    s[0] = (char)('0' + v / 100 % 10);
    s[1] = (char)('0' + v / 10 % 10);
    s[2] = (char)('0' + v % 10);
    s[3] = 0;
}

static void dev_nodes(struct usbdev *d)
{
    char p[24];
    struct inode *ip;
    cred_kernel(1);
    fs_create(fs_ipath(mount_devroot()), "bus", S_IFDIR | 0755, &ip);
    fs_create(fs_ipath(mount_devroot()), "bus/usb", S_IFDIR | 0755, &ip);
    memcpy(p, "bus/usb/", 8);
    put3(p + 8, d->busnum);
    fs_create(fs_ipath(mount_devroot()), p, S_IFDIR | 0755, &ip);
    fs_mknod(fs_ipath(mount_devroot()), d->node, S_IFCHR | 0660, DEV(USBFS_MAJOR, (uint32_t)d->minor));
    cred_kernel(0);
    sysfs_usb_add(d->minor, d->name, DEV(USBFS_MAJOR, (uint32_t)d->minor));
}

/* a transfer done: to its file's list (or its waiter, or freed) */
static void kurb_finish(struct kurb *k)
{
    k->done = 1;
    if (k->sync) {
        wakeup(k);
        return;
    }
    struct usb_client *c = k->c;
    if (!c) {
        kurb_free(k);
        return;
    }
    k->next = 0;
    *c->dtail = k;
    c->dtail = &k->next;
    wakeup(c);
    poll_wake_key(c);                   /* (usbfs_poll's key) */
}

/* take k off its host's in-flight list */
static void inflight_del(struct usb_host *h, struct kurb *k)
{
    for (struct kurb **pp = &h->inflight; *pp; pp = &(*pp)->next)
        if (*pp == k) {
            *pp = k->next;
            return;
        }
}

/* the device went: its node and directory with it, its transfers done
   with ENODEV; freed when its last file closes */
static void dev_gone(struct usbdev *d)
{
    if (d->gone)
        return;
    d->gone = 1;
    cred_kernel(1);
    fs_unlink(fs_ipath(mount_devroot()), d->node);
    cred_kernel(0);
    sysfs_usb_remove(d->minor, d->name, DEV(USBFS_MAJOR, (uint32_t)d->minor));
    struct usb_host *h = d->h;
    for (struct kurb **pp = &h->inflight; *pp;) {
        struct kurb *k = *pp;
        if (k->d != d) {
            pp = &k->next;
            continue;
        }
        *pp = k->next;
        k->status = -ENODEV;
        k->actual = 0;
        kurb_finish(k);
    }
    wakeup(&poll_chan);
}

static void dev_release(struct usbdev *d)
{
    if (!d->gone || d->opens)
        return;
    kfree(d->desc);
    struct usb_host *h = d->h;
    memset(d, 0, sizeof *d);
    host_put(h);
}

/* ADD: a device rumpusb has */
static long dev_add(struct usb_host *h, uint32_t hid, const unsigned char *p, uint32_t len)
{
    struct rpusb_dev rd;
    if (len < sizeof rd)
        return -EINVAL;
    memcpy(&rd, p, sizeof rd);
    if (rd.desclen > len - sizeof rd || rd.desclen < 18 || rd.desclen > 65536 || rd.bus >= NBUS)
        return -EINVAL;
    for (int i = 0; i < NDEV; i++)
        if (devs[i].used && !devs[i].gone && devs[i].h == h && devs[i].hid == hid)
            return -EEXIST;
    int bn = h->bus[rd.bus];
    if (!bn) {                          /* (its controller's first device: a bus number for it) */
        for (int b = 1; b <= NBUS && !bn; b++)
            if (!bus_used[b])
                bn = b;
        if (!bn)
            return -ENOSPC;
        bus_used[bn] = 1;
        h->bus[rd.bus] = bn;
    }
    int mi = -1;
    for (int i = 0; i < NDEV && mi < 0; i++)
        if (!devs[i].used)
            mi = i;
    if (mi < 0)
        return -ENOSPC;
    unsigned char *desc = kmalloc(rd.desclen);
    if (!desc)
        return -ENOMEM;
    memcpy(desc, p + sizeof rd, rd.desclen);
    uint32_t at = (uint32_t)sizeof rd + rd.desclen;
    struct usbdev *d = &devs[mi];
    memset(d, 0, sizeof *d);
    d->used = 1;
    d->h = h;
    h->refs++;
    d->hid = hid;
    d->busnum = bn;
    d->devnum = rd.addr ? rd.addr : 1;
    d->minor = mi;
    d->speed = rd.speed;
    d->config = rd.config;
    d->port = rd.port;
    d->desc = desc;
    d->desclen = rd.desclen;
    for (int k = 0; k < 3; k++) {       /* (the strings: if all came) */
        if (rd.strlen[k] > 126 || at + rd.strlen[k] > len)
            break;
        for (uint32_t i = 0; i < rd.strlen[k]; i++)
            d->str[k][i] = p[at + i] >= ' ' && p[at + i] != 0x7F ? (char)p[at + i] : '?';
        at += rd.strlen[k];
    }
    ksnprintf(d->name, sizeof d->name, "%d-%d", bn, rd.port);
    for (int i = 0; i < NDEV; i++)      /* (two on one bus with one port number: behind a hub) */
        if (i != mi && devs[i].used && !devs[i].gone && strcmp(devs[i].name, d->name) == 0) {
            ksnprintf(d->name, sizeof d->name, "%d-%d.%d", bn, rd.port, d->devnum);
            break;
        }
    memcpy(d->node, "bus/usb/", 8);
    put3(d->node + 8, bn);
    d->node[11] = '/';
    put3(d->node + 12, d->devnum);
    dev_nodes(d);
    return 0;
}

/* ---- the program's side: /dev/bus/usb/BBB/DDD ------------------------- */

int usbfs_open(uint32_t rdev, struct file **out, int flags)
{
    struct usbdev *d = dev_of_minor(rdev & 0xFF);
    if (!d || d->gone)
        return -ENODEV;
    struct usb_client *c = kzalloc(sizeof *c);
    struct file *f = c ? file_new(FILE_USBFS, flags) : 0;
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    c->d = d;
    c->dtail = &c->done;
    d->opens++;                         /* (held across the wait below) */
    if (!d->host_open) {
        long r = hcall(d, RPUSB_OPEN, d->hid, 0, 0);
        if (r == 0 && !d->gone)
            d->host_open = 1;
        else if (!d->host_open) {       /* (another opener may have done it meanwhile) */
            d->opens--;
            dev_release(d);
            kfree(c);
            file_put(f);
            return r ? (int)r : -ENODEV;
        }
    }
    c->next = d->clients;
    d->clients = c;
    f->priv = c;
    *out = f;
    return 0;
}

void usbfs_close(struct file *f)
{
    struct usb_client *c = f->priv;
    if (!c)
        return;
    struct usbdev *d = c->d;
    for (struct usb_client **pp = &d->clients; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    /* its transfers still in flight: freed when they end; their
       endpoints' queues ended, unless the device is let go anyway */
    uint32_t eps = 0, ep0 = 0;
    for (struct kurb *k = d->h->inflight; k; k = k->next)
        if (k->c == c) {
            k->c = 0;
            if ((k->ep & 15) == 0)
                ep0 = 1;
            else
                eps |= 1u << ((k->ep & 15) | (k->in ? 16 : 0));
        }
    while (c->done) {
        struct kurb *k = c->done;
        c->done = k->next;
        kurb_free(k);
    }
    d->opens--;
    if (d->opens == 0 && d->host_open) {
        hsend(d, RPUSB_CLOSE, 0);       /* (rumpusb: its pipes aborted and closed) */
        d->host_open = 0;
    } else {
        for (int i = 1; i < 32; i++)
            if (eps & (1u << i))
                hsend(d, RPUSB_CANCEL, (uint32_t)((i & 15) | (i & 16 ? 0x80 : 0)));
        if (ep0)
            hsend(d, RPUSB_CANCEL, 0);
    }
    kfree(c);
    f->priv = 0;
    dev_release(d);
}

long usbfs_read(struct file *f, uint64_t *off, void *buf, uint64_t n)
{
    struct usb_client *c = f->priv;
    struct usbdev *d = c->d;
    if (d->gone)
        return -ENODEV;                 /* (unplugged: as Linux's, not its old descriptors) */
    if (*off >= d->desclen)
        return 0;
    if (n > d->desclen - *off)
        n = d->desclen - *off;
    memcpy(buf, d->desc + *off, n);
    *off += n;
    return (long)n;
}

int usbfs_poll(struct file *f)
{
    struct usb_client *c = f->priv;
    poll_key(c);                        /* (a finished URB: poll_wake_key(c); gone: all woken) */
    int m = c->done ? POLLOUT | POLLWRNORM : 0;
    if (c->d->gone)
        m |= POLLERR | POLLHUP;
    return m;
}

static int32_t urb_errno(int32_t st)
{
    switch (st) {
    case 0: return 0;
    case RPUSB_E_CANCELLED: return -ENOENT;
    case RPUSB_E_PIPE: return -EPIPE;
    case RPUSB_E_TIMEOUT: return -ETIMEDOUT;
    case RPUSB_E_OVERFLOW: return -EOVERFLOW;
    case RPUSB_E_NODEV: return -ENODEV;
    case RPUSB_E_SHORT: return -EREMOTEIO;
    default: return -EPROTO;
    }
}

/* a transfer to rumpusb: k (its tag given here, put in flight); setup:
   a control transfer's 8 bytes; out: its OUT data (len bytes, kernel) */
static long kurb_send(struct kurb *k, const void *setup, const void *out, uint32_t flags)
{
    struct usbdev *d = k->d;
    struct usb_host *h = d->h;
    uint32_t isob = k->niso * 4, sl = setup ? 8 : 0, ol = k->in ? 0 : k->len;
    struct hmsg *m = msg_new(d, RPUSB_SUBMIT, isob + sl + ol);
    if (!m)
        return -ENOMEM;
    k->tag = ++h->next_tag;
    m->h.tag = k->tag;
    m->h.arg[0] = k->ltype == 0 ? RPUSB_T_ISOC : k->ltype == 1 ? RPUSB_T_INTR
                : k->ltype == 2 ? RPUSB_T_CONTROL : RPUSB_T_BULK;
    m->h.arg[1] = k->ep;
    m->h.arg[2] = k->len;
    m->h.arg[3] = k->niso;
    m->h.arg[4] = flags;
    char *p = m->data;
    if (isob)
        memcpy(p, k->isolen, isob);
    if (sl)
        memcpy(p + isob, setup, 8);
    if (ol)
        memcpy(p + isob + sl, out, ol);
    k->next = h->inflight;
    h->inflight = k;
    enqueue(h, m);
    return 0;
}

/* a CONTROL or BULK ioctl: sent, waited for (timeout ms; 0 none); bytes
   moved, or -errno. *k left to its completion if the wait ends early */
static long kurb_wait(struct kurb *k, uint32_t timeout)
{
    struct usbdev *d = k->d;
    uint64_t until = timeout ? ticks + ((uint64_t)timeout * HZ + 999) / 1000 : 0;
    int cancelled = 0, timedout = 0;
    while (!k->done) {
        int r = until && !cancelled ? sleep_until(k, until) : sleep_on(k);
        if (k->done)
            break;
        if (r < 0) {                    /* a signal: given up, freed when it ends */
            k->sync = 0;
            k->c = 0;
            hsend(d, RPUSB_CANCEL, k->ep);
            return -EINTR;
        }
        if (until && !cancelled && ticks >= until) {
            hsend(d, RPUSB_CANCEL, k->ep);   /* (its end comes back cancelled) */
            cancelled = timedout = 1;
        }
    }
    long r = k->status ? (timedout && k->status == -ENOENT ? -ETIMEDOUT : k->status) : (long)k->actual;
    return r;
}

static struct kurb *kurb_new(struct usb_client *c, int ltype, uint8_t ep, int in, uint32_t len)
{
    struct kurb *k = kzalloc(sizeof *k);
    if (!k)
        return 0;
    k->d = c->d;
    k->c = c;
    k->ltype = ltype;
    k->ep = ep;
    k->in = (uint8_t)(in != 0);
    k->len = len;
    return k;
}

static long do_control(struct usb_client *c, unsigned long arg)
{
    unsigned char a[24];
    if (copy_from_user(a, arg, sizeof a))
        return -EFAULT;
    uint16_t wlen = (uint16_t)(a[6] | a[7] << 8);
    uint32_t timeout;
    uint64_t data;
    memcpy(&timeout, a + 8, 4);
    memcpy(&data, a + 16, 8);
    if (wlen > MAXCTL)
        return -EINVAL;
    int in = (a[0] & 0x80) != 0;
    struct kurb *k = kurb_new(c, 2, 0, in, wlen);
    if (!k)
        return -ENOMEM;
    k->sync = 1;
    void *out = 0;
    if (!in && wlen) {
        if (!(out = kmalloc(wlen))) {
            kfree(k);
            return -ENOMEM;
        }
        if (copy_from_user(out, data, wlen)) {
            kfree(out);
            kfree(k);
            return -EFAULT;
        }
    }
    long r = kurb_send(k, a, out, 0);   /* (the setup packet: the first 8 bytes, as they are) */
    kfree(out);
    if (r < 0) {
        kfree(k);
        return r;
    }
    r = kurb_wait(k, timeout);
    if (r == -EINTR)
        return r;                       /* (k: its completion's) */
    if (r > 0 && in && k->data && copy_to_user(data, k->data, (uint64_t)r < k->datalen ? (uint64_t)r : k->datalen))
        r = -EFAULT;
    kurb_free(k);
    return r;
}

static long do_bulk(struct usb_client *c, unsigned long arg)
{
    unsigned char a[24];
    if (copy_from_user(a, arg, sizeof a))
        return -EFAULT;
    uint32_t ep, len, timeout;
    uint64_t data;
    memcpy(&ep, a, 4);
    memcpy(&len, a + 4, 4);
    memcpy(&timeout, a + 8, 4);
    memcpy(&data, a + 16, 8);
    if (len > RPUSB_URB_MAX || (ep & 0x7F) == 0 || ep > 0xFF)
        return -EINVAL;
    int in = (ep & 0x80) != 0;
    struct kurb *k = kurb_new(c, 3, (uint8_t)ep, in, len);
    if (!k)
        return -ENOMEM;
    k->sync = 1;
    void *out = 0;
    if (!in && len) {
        if (!(out = kmalloc(len))) {
            kfree(k);
            return -ENOMEM;
        }
        if (copy_from_user(out, data, len)) {
            kfree(out);
            kfree(k);
            return -EFAULT;
        }
    }
    long r = kurb_send(k, 0, out, 0);
    kfree(out);
    if (r < 0) {
        kfree(k);
        return r;
    }
    r = kurb_wait(k, timeout);
    if (r == -EINTR)
        return r;
    if (r > 0 && in && k->data && copy_to_user(data, k->data, (uint64_t)r < k->datalen ? (uint64_t)r : k->datalen))
        r = -EFAULT;
    kurb_free(k);
    return r;
}

static long do_submit(struct usb_client *c, unsigned long arg)
{
    unsigned char u[URB_SIZE];
    if (copy_from_user(u, arg, sizeof u))
        return -EFAULT;
    int ltype = u[URB_TYPE];
    uint8_t ep = u[URB_ENDPOINT];
    uint32_t flags, npk;
    int32_t buflen;
    uint64_t ubuf;
    memcpy(&flags, u + URB_FLAGS, 4);
    memcpy(&ubuf, u + URB_BUFFER, 8);
    memcpy(&buflen, u + URB_BUFLEN, 4);
    memcpy(&npk, u + URB_NPACKETS, 4);
    if (ltype > 3 || buflen < 0 || (uint32_t)buflen > RPUSB_URB_MAX + 8)
        return -EINVAL;
    uint32_t len = (uint32_t)buflen;
    unsigned char setup[8];
    int in;
    struct kurb *k;
    if (ltype == 2) {                   /* control: the setup packet leads the buffer */
        if (len < 8 || copy_from_user(setup, ubuf, 8))
            return len < 8 ? -EINVAL : -EFAULT;
        uint16_t wlen = (uint16_t)(setup[6] | setup[7] << 8);
        if (wlen > len - 8)
            return -EINVAL;
        in = (setup[0] & 0x80) != 0;
        k = kurb_new(c, 2, 0, in, wlen);
    } else {
        if ((ep & 0x7F) == 0)
            return -EINVAL;
        in = (ep & 0x80) != 0;
        if (ltype == 0) {
            if (npk == 0 || npk > RPUSB_MAX_ISO)
                return -EINVAL;
        } else if (len > RPUSB_URB_MAX)
            return -EINVAL;
        k = kurb_new(c, ltype, ep, in, len);
    }
    if (!k)
        return -ENOMEM;
    k->uurb = arg;
    k->ubuf = ubuf;
    if (ltype == 0) {                   /* isochronous: the packets' lengths after the urb */
        k->niso = npk;
        if (!(k->isolen = kzalloc((size_t)npk * 3 * 4))) {
            kfree(k);
            return -ENOMEM;
        }
        uint64_t total = 0;
        for (uint32_t j = 0; j < npk; j++) {
            unsigned char dsc[ISO_DESC];
            if (copy_from_user(dsc, arg + URB_SIZE + (uint64_t)j * ISO_DESC, ISO_DESC)) {
                kurb_free(k);
                return -EFAULT;
            }
            memcpy(&k->isolen[j], dsc, 4);
            total += k->isolen[j];
        }
        if (total > RPUSB_URB_MAX || total > len) {
            kurb_free(k);
            return -EINVAL;
        }
        k->len = (uint32_t)total;
    }
    void *out = 0;
    if (!in && k->len) {
        if (!(out = kmalloc(k->len))) {
            kurb_free(k);
            return -ENOMEM;
        }
        if (copy_from_user(out, ubuf + (ltype == 2 ? 8 : 0), k->len)) {
            kfree(out);
            kurb_free(k);
            return -EFAULT;
        }
    }
    uint32_t rf = ((flags & URB_SHORT_NOT_OK) && in ? 1 : 0) | ((flags & URB_ZERO_PACKET) && !in ? 2 : 0);
    long r = kurb_send(k, ltype == 2 ? setup : 0, out, rf);
    kfree(out);
    if (r < 0)
        kurb_free(k);
    return r;
}

/* the next transfer done: its results into the program's urb and buffer,
   the urb's address at arg */
static long do_reap(struct usb_client *c, unsigned long arg, int wait, int nonblock)
{
    while (!c->done) {
        if (c->d->gone)
            return -ENODEV;
        if (!wait || nonblock)
            return -EAGAIN;
        if (sleep_on(c) < 0)
            return -EINTR;
    }
    struct kurb *k = c->done;
    c->done = k->next;
    if (!c->done)
        c->dtail = &c->done;
    long r = 0;
    if (k->in && k->data) {
        if (k->ltype == 0) {
            uint64_t off = 0;
            for (uint32_t j = 0; j < k->niso && !r; j++) {
                uint32_t got = k->isolen[k->niso + j];
                if (got > k->isolen[j])
                    got = k->isolen[j];
                if (got && off + got <= k->datalen && copy_to_user(k->ubuf + off, k->data + off, got))
                    r = -EFAULT;
                off += k->isolen[j];
            }
        } else if (k->datalen && copy_to_user(k->ubuf + (k->ltype == 2 ? 8 : 0), k->data, k->datalen)) {
            r = -EFAULT;
        }
    }
    int32_t st = k->status, errors = 0, zero = 0;
    uint32_t actual = k->actual;
    for (uint32_t j = 0; j < k->niso; j++) {
        uint32_t got = k->isolen[k->niso + j];
        int32_t s = (int32_t)k->isolen[2 * k->niso + j];
        errors += s != 0;
        if (copy_to_user(k->uurb + URB_SIZE + (uint64_t)j * ISO_DESC + 4, &got, 4)
            || copy_to_user(k->uurb + URB_SIZE + (uint64_t)j * ISO_DESC + 8, &s, 4))
            r = -EFAULT;
    }
    if (copy_to_user(k->uurb + URB_STATUS, &st, 4) || copy_to_user(k->uurb + URB_ACTUAL, &actual, 4)
        || copy_to_user(k->uurb + URB_START_FRAME, &zero, 4) || copy_to_user(k->uurb + URB_ERRORS, &errors, 4))
        r = -EFAULT;
    uint64_t uurb = k->uurb;
    kurb_free(k);
    if (r == 0 && put_user(uurb, arg))
        r = -EFAULT;
    return r;
}

/* DISCARDURB: that URB alone (its end comes back cancelled; the others
   on its endpoint go on: rumpusb's RPUSB_CANCEL_ONE) */
static long do_discard(struct usb_client *c, unsigned long arg)
{
    for (struct kurb *k = c->d->h->inflight; k; k = k->next)
        if (k->c == c && k->uurb == arg) {
            struct usbdev *d = c->d;
            struct hmsg *m;
            if (d->gone || d->h->dead || !(m = msg_new(d, RPUSB_CANCEL, 0)))
                return 0;               /* (gone: it ends anyway) */
            m->h.tag = k->tag;
            m->h.arg[0] = RPUSB_CANCEL_ONE;
            m->h.arg[1] = k->ltype == 2 ? 0 : k->ep;
            enqueue(d->h, m);
            return 0;
        }
    return -EINVAL;
}

static long do_claim(struct usb_client *c, uint32_t ifno)
{
    if (ifno >= 32)
        return -EINVAL;
    if (c->claimed & (1u << ifno))
        return 0;
    for (struct usb_client *o = c->d->clients; o; o = o->next)
        if (o != c && (o->claimed & (1u << ifno)))
            return -EBUSY;
    long r = hcall(c->d, RPUSB_CLAIM, ifno, 0, 0);
    if (r == 0)
        c->claimed |= 1u << ifno;
    return r == -ENOENT ? -EINVAL : r;
}

static int linux_speed(uint8_t s)
{
    /* NetBSD's 1 low, 2 full, 3 high, 4 super, 5 super+ -> Linux's
       USB_SPEED_LOW 1, FULL 2, HIGH 3, SUPER 5, SUPER_PLUS 6 */
    return s >= 4 ? s + 1 : s;
}

long usbfs_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct usb_client *c = f->priv;
    struct usbdev *d = c->d;
    if (((req >> 8) & 0xFF) != 'U')
        return -ENOTTY;
    int nr = (int)(req & 0xFF);
    if (d->gone && nr != U_REAPURB && nr != U_REAPURBNDELAY && nr != U_DISCARDURB)
        return -ENODEV;
    uint32_t v = 0;
    switch (nr) {
    case U_CONTROL:
        return do_control(c, arg);
    case U_BULK:
        return do_bulk(c, arg);
    case U_RESETEP:
        return 0;
    case U_SETINTERFACE: {
        uint32_t a[2];
        if (copy_from_user(a, arg, sizeof a))
            return -EFAULT;
        long r = hcall(d, RPUSB_SET_ALT, a[0], a[1], 0);
        return r == -ENOENT ? -EINVAL : r;
    }
    case U_SETCONFIGURATION: {
        int32_t cv;
        if (copy_from_user(&cv, arg, 4))
            return -EFAULT;
        uint32_t val = cv < 0 ? 0 : (uint32_t)cv;
        long r = hcall(d, RPUSB_SET_CONFIG, val, 0, 0);
        if (r == 0)
            d->config = (uint8_t)val;
        return r;
    }
    case U_GETDRIVER:
    case U_DISCONNECT:
        return -ENODATA;                /* (no driver in the kernel: rumpusb has them all) */
    case U_IOCTL:
        return -ENODATA;
    case U_CONNECT:
        return 0;
    case U_SUBMITURB:
        return do_submit(c, arg);
    case U_DISCARDURB:
        return do_discard(c, arg);
    case U_REAPURB:
        return do_reap(c, arg, 1, (f->flags & O_NONBLOCK) != 0);
    case U_REAPURBNDELAY:
        return do_reap(c, arg, 0, 1);
    case U_CLAIMINTERFACE:
    case U_DISCONNECT_CLAIM:
        if (copy_from_user(&v, arg, 4))
            return -EFAULT;
        return do_claim(c, v);
    case U_RELEASEINTERFACE:
        if (copy_from_user(&v, arg, 4))
            return -EFAULT;
        if (v >= 32 || !(c->claimed & (1u << v)))
            return -EINVAL;
        c->claimed &= ~(1u << v);
        return 0;
    case U_CONNECTINFO: {
        unsigned char ci[8] = { 0 };
        uint32_t dn = (uint32_t)d->devnum;
        memcpy(ci, &dn, 4);
        ci[4] = d->speed == 1;
        return copy_to_user(arg, ci, sizeof ci) ? -EFAULT : 0;
    }
    case U_RESET:                       /* (rumpusb enumerates it anew: the same device here) */
        return hcall(d, RPUSB_RESET, 0, 0, 0);
    case U_CLEAR_HALT: {
        if (copy_from_user(&v, arg, 4))
            return -EFAULT;
        long r = hcall(d, RPUSB_CLEAR_HALT, v, 0, 0);
        return r == -ENOENT ? -EINVAL : r;
    }
    case U_GET_CAPABILITIES:
        v = CAP_ZERO_PACKET | CAP_NO_PACKET_SIZE_LIM | CAP_REAP_AFTER_DISCONNECT | CAP_CONNINFO_EX;
        return copy_to_user(arg, &v, 4) ? -EFAULT : 0;
    case U_GET_SPEED:
        return linux_speed(d->speed);
    case U_CONNINFO_EX: {
        /* struct usbdevfs_conninfo_ex: size, busnum, devnum, speed (u32),
           num_ports, ports[7] */
        unsigned char ci[28] = { 0 };
        uint32_t w[4] = { sizeof ci, (uint32_t)d->busnum, (uint32_t)d->devnum, (uint32_t)linux_speed(d->speed) };
        memcpy(ci, w, sizeof w);
        ci[16] = 1;
        ci[17] = d->port;
        uint64_t n = (req >> 16) & 0x3FFF;
        if (n > sizeof ci)
            n = sizeof ci;
        return copy_to_user(arg, ci, n) ? -EFAULT : 0;
    }
    default:
        return -ENOTTY;
    }
}

/* ---- rumpusb's side: /dev/usb-host ------------------------------------ */

int usbhost_open(struct file **out, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    struct usb_host *h = kzalloc(sizeof *h);
    struct file *f = h ? file_new(FILE_USBHOST, flags) : 0;
    if (!f) {
        kfree(h);
        return -ENOMEM;
    }
    h->refs = 1;
    h->qtail = &h->queue;
    f->priv = h;
    *out = f;
    return 0;
}

static void msg_fail(struct hmsg *m)
{
    if (!m->want || m->abandoned) {
        msg_free(m);
        return;
    }
    m->status = RPUSB_E_NODEV;
    m->state = M_DONE;
    wakeup(m);
}

void usbhost_close(struct file *f)
{
    struct usb_host *h = f->priv;
    h->dead = 1;
    for (int i = 0; i < NDEV; i++)
        if (devs[i].used && devs[i].h == h) {
            dev_gone(&devs[i]);
            dev_release(&devs[i]);
        }
    while (h->inflight) {               /* (dev_gone ended its devices': none left) */
        struct kurb *k = h->inflight;
        h->inflight = k->next;
        k->status = -ENODEV;
        kurb_finish(k);
    }
    while (h->queue) {
        struct hmsg *m = h->queue;
        h->queue = m->next;
        msg_fail(m);
    }
    h->qtail = &h->queue;
    while (h->open) {
        struct hmsg *m = h->open;
        h->open = m->next;
        msg_fail(m);
    }
    for (int b = 0; b < NBUS; b++)
        if (h->bus[b])
            bus_used[h->bus[b]] = 0;
    wakeup(&poll_chan);
    host_put(h);
}

int usbhost_poll(struct file *f)
{
    struct usb_host *h = f->priv;
    poll_key(h);                        /* (a message queued: poll_wake_key(h)) */
    return (h->queue ? POLLIN : 0) | POLLOUT;
}

/* the size of the message a read would take now, waited for as usbhost_read
   waits: what rw_user's buffer needs, where the most a message may be is a
   megabyte and most are a header and a few bytes (ticket 0082: a megabyte
   allocated, mapped and unmapped for each read was most of rumpusb's
   kernel time) */
long usbhost_next_len(struct file *f)
{
    struct usb_host *h = f->priv;
    while (!h->queue) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(h) < 0)
            return -EINTR;
    }
    return (long)(sizeof h->queue->h + h->queue->h.len);
}

long usbhost_read(struct file *f, void *buf, uint64_t n)
{
    struct usb_host *h = f->priv;
    while (!h->queue) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(h) < 0)
            return -EINTR;
    }
    struct hmsg *m = h->queue;
    if (n < sizeof m->h + m->h.len)
        return -EINVAL;                 /* (it stays queued) */
    unqueue(h, m);
    memcpy(buf, &m->h, sizeof m->h);
    if (m->h.len)
        memcpy((char *)buf + sizeof m->h, m->data, m->h.len);
    long done = (long)(sizeof m->h + m->h.len);
    if (!m->want) {
        msg_free(m);
    } else {
        kfree(m->data);                 /* (its answer has none) */
        m->data = 0;
        m->h.len = 0;
        m->state = M_OPEN;
        m->next = h->open;
        h->open = m;
    }
    return done;
}

/* COMPLETE: a transfer's end */
static long complete(struct usb_host *h, const struct rpusb_hdr *hd, const unsigned char *p)
{
    struct kurb *k = h->inflight;
    while (k && k->tag != hd->tag)
        k = k->next;
    if (!k)
        return 0;                       /* (ended already: its device went, or a CANCEL's echo) */
    inflight_del(h, k);
    uint32_t niso = hd->arg[3], isob = niso * 8;
    if (niso != k->niso || isob > hd->len) {
        niso = 0;
        isob = 0;
    }
    k->status = urb_errno(hd->status);
    k->actual = hd->arg[0] < k->len ? hd->arg[0] : k->len;
    for (uint32_t j = 0; j < niso; j++) {
        uint32_t got, st;
        memcpy(&got, p + 8 * j, 4);
        memcpy(&st, p + 8 * j + 4, 4);
        k->isolen[k->niso + j] = got < k->isolen[j] ? got : k->isolen[j];
        k->isolen[2 * k->niso + j] = st ? (uint32_t)-EXDEV : 0;
    }
    uint32_t dl = hd->len - isob;
    if (dl > k->len)
        dl = k->len;
    if (k->in && dl) {
        if ((k->data = kmalloc(dl))) {
            memcpy(k->data, p + isob, dl);
            k->datalen = dl;
        } else {
            k->status = -ENOMEM;
            k->actual = 0;
        }
    }
    if (k->ltype != 0 && k->in && k->actual > k->datalen)
        k->actual = k->datalen;
    kurb_finish(k);
    return 0;
}

long usbhost_write(struct file *f, const void *buf, uint64_t n)
{
    struct usb_host *h = f->priv;
    struct rpusb_hdr hd;
    if (n < sizeof hd)
        return -EINVAL;
    memcpy(&hd, buf, sizeof hd);
    if (hd.magic != RPUSB_MAGIC || hd.len != n - sizeof hd)
        return -EINVAL;
    const unsigned char *p = (const unsigned char *)buf + sizeof hd;
    long r = 0;
    switch (hd.op) {
    case RPUSB_ADD:
        r = dev_add(h, hd.arg[0], p, hd.len);
        break;
    case RPUSB_REMOVE:
        for (int i = 0; i < NDEV; i++)
            if (devs[i].used && !devs[i].gone && devs[i].h == h && devs[i].hid == hd.arg[0]) {
                dev_gone(&devs[i]);
                dev_release(&devs[i]);
            }
        break;
    case RPUSB_COMPLETE:
        r = complete(h, &hd, p);
        break;
    default: {                          /* an answer to a request */
        struct hmsg **pp = &h->open, *m = 0;
        for (; *pp; pp = &(*pp)->next)
            if ((*pp)->h.tag == hd.tag) {
                m = *pp;
                *pp = m->next;
                break;
            }
        if (!m)
            return -ENOENT;
        if (m->abandoned) {
            msg_free(m);
            break;
        }
        m->status = hd.status;
        m->a0 = hd.arg[0];
        m->state = M_DONE;
        wakeup(m);
    }
    }
    return r < 0 ? r : (long)n;
}

/* sysfs's attributes (fs/sysfs.c's usb_attrs, by number) */
long usbfs_sysfs_attr(int idx, int which, char *buf, size_t n)
{
    struct usbdev *d = idx >= 0 && idx < NDEV && devs[idx].used ? &devs[idx] : 0;
    if (!d || n == 0)
        return 0;
    const unsigned char *dd = d->desc;  /* the device descriptor */
    static const char *const speeds[] = { "12", "1.5", "12", "480", "5000", "10000" };
    switch (which) {
    case 0: return ksnprintf(buf, n, "%d:%d\n", USBFS_MAJOR, d->minor);
    case 1: {
        return ksnprintf(buf, n, "MAJOR=%d\nMINOR=%d\nDEVNAME=%s\nDEVTYPE=usb_device\nDRIVER=usb\n"
                         "PRODUCT=%x/%x/%x\nTYPE=%d/%d/%d\nBUSNUM=%03d\nDEVNUM=%03d\n",
                         USBFS_MAJOR, d->minor, d->node, dd[8] | dd[9] << 8, dd[10] | dd[11] << 8,
                         dd[12] | dd[13] << 8, dd[4], dd[5], dd[6], d->busnum, d->devnum);
    }
    case 2: return ksnprintf(buf, n, "%d\n", d->busnum);
    case 3: return ksnprintf(buf, n, "%d\n", d->devnum);
    case 4: return ksnprintf(buf, n, "%s\n", speeds[d->speed < 6 ? d->speed : 0]);
    case 5: return d->config ? ksnprintf(buf, n, "%d\n", d->config) : ksnprintf(buf, n, "\n");
    case 6: {
        size_t k = d->desclen < n ? d->desclen : n;
        memcpy(buf, d->desc, k);
        return (long)k;
    }
    case 7: return ksnprintf(buf, n, "%04x\n", dd[8] | dd[9] << 8);
    case 8: return ksnprintf(buf, n, "%04x\n", dd[10] | dd[11] << 8);
    case 9: return ksnprintf(buf, n, "%04x\n", dd[12] | dd[13] << 8);
    case 10: return ksnprintf(buf, n, "%d\n", dd[17]);
    case 11: return ksnprintf(buf, n, "%02x\n", dd[4]);
    case 12: return ksnprintf(buf, n, "%d\n", d->port);
    case 13: case 14: case 15:          /* manufacturer, product, serial */
        return d->str[which - 13][0] ? ksnprintf(buf, n, "%s\n", d->str[which - 13]) : 0;
    default: return 0;
    }
}

/* interface ifno's descriptor (setting 0) in the device's configuration
   (or its first), or 0 */
static const unsigned char *if_desc(const struct usbdev *d, int ifno)
{
    const unsigned char *p = d->desc + 18, *e = d->desc + d->desclen, *first = 0;
    while (p + 9 <= e) {                /* each configuration */
        uint32_t tot = (uint32_t)(p[2] | p[3] << 8);
        if (p[1] != 2 || tot < 9 || tot > (uint32_t)(e - p))
            break;
        if (!first)
            first = p;
        if (p[5] == d->config) {
            first = p;
            break;
        }
        p += tot;
    }
    if (!first)
        return 0;
    const unsigned char *c = first, *ce = first + (c[2] | c[3] << 8);
    for (const unsigned char *x = c; x + 2 <= ce && x[0] >= 2; x += x[0])
        if (x[1] == 4 && x[0] >= 9 && x + 9 <= ce && x[2] == ifno && x[3] == 0)
            return x;
    return 0;
}

long usbfs_sysfs_if_attr(int idx, int ifno, int which, char *buf, size_t n)
{
    struct usbdev *d = idx >= 0 && idx < NDEV && devs[idx].used ? &devs[idx] : 0;
    const unsigned char *x = d && n ? if_desc(d, ifno) : 0;
    if (!x)
        return 0;
    const unsigned char *dd = d->desc;
    switch (which) {
    case 0:
        return ksnprintf(buf, n, "DEVTYPE=usb_interface\nPRODUCT=%x/%x/%x\nTYPE=%d/%d/%d\nINTERFACE=%d/%d/%d\n",
                         dd[8] | dd[9] << 8, dd[10] | dd[11] << 8, dd[12] | dd[13] << 8, dd[4], dd[5], dd[6],
                         x[5], x[6], x[7]);
    case 1: return ksnprintf(buf, n, "%02x\n", x[2]);
    case 2: return ksnprintf(buf, n, "%2d\n", x[3]);
    case 3: return ksnprintf(buf, n, "%02x\n", x[5]);
    case 4: return ksnprintf(buf, n, "%02x\n", x[6]);
    case 5: return ksnprintf(buf, n, "%02x\n", x[7]);
    case 6: return ksnprintf(buf, n, "%02x\n", x[4]);
    default: return 0;
    }
}

int usbfs_file_dev(struct file *f, char *name, size_t n, int *config)
{
    struct usb_client *c = f && f->kind == FILE_USBFS ? f->priv : 0;
    if (!c || c->d->gone)
        return -ENODEV;
    ksnprintf(name, n, "%s", c->d->name);
    *config = c->d->config ? c->d->config : 1;
    return c->d->minor;
}

void usbfs_make_nodes(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "usb-host", S_IFCHR | 0600, DEV_USBHOST);
}
