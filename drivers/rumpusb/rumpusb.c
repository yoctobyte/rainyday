/* rumpusb: a USB host controller (xHCI, EHCI, OHCI, UHCI) driven by
   NetBSD's own USB stack, in a rump kernel, as a process over the device
   gate (ticket 0080). The first step: the controller attaches, its root hub
   and what is plugged in are found, and NetBSD's autoconfiguration says so
   (a device with no NetBSD driver in this kernel: "... not configured").
   Later steps serve the devices to programs (libusb; ticket 0080).
     rumpusb [-v] [-s SECONDS] [-S SOCKET] [-m MODE] [-K] [-i USEC] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first USB controller there
   (PCI class 0c03). -v: NetBSD's autoconfiguration messages in full.
   -s: an MSi2500 SDR found streams for so many seconds, each reported
   (rdusb.c, the NetBSD side: every device nothing else takes is rdusb's,
   its descriptors said).
   -S: the socket programs reach its devices by (default /run/rumpusb.sock;
   "-" none), -m its mode (octal, default 600: root's alone). Its clients
   are libusb's programs (drivers/libusb: libusb-1.0's backend for it);
   drivers/lib/rpusb.h has what is said. And where the kernel has usbfs
   (/dev/usb-host there; -K: not used), its devices are the kernel's
   /dev/bus/usb too, for programs that use Linux's libusb unchanged.
   -i: an xHCI's interrupt moderation, in microseconds (default 40, as
   Linux's xhci; 0: NetBSD's own). NetBSD puts Intel's at 250 us (a
   LynxPoint rate), and with one transfer at a time (a stick's commands,
   a control request) every transfer waited for it: ~250 us each against
   Linux's ~40 (ticket 0082). Set here, after NetBSD started the
   controller, in the interrupter's IMOD register, which its driver writes
   only when it starts or resumes (and then puts back what it read: this).
   EHCI's like setting (USBCMD's threshold, NetBSD 2 microframes, Linux 1)
   is left: USBCMD is written by its driver as it runs.
   The host side (the rump kernel's memory, the PCI hypercalls) is
   lib/rumphost.c, as rumpnic's.
   RDUSB_LAT=N in the environment (debug, ticket 0082): every N transfers,
   their average times on the host's clock: submit to callback, submit to
   the controller's interrupt, the interrupt to its handler's start, the
   handler, its unschedule, and from then to the callback. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <execinfo.h>
#include <time.h>
#include <rump/rump.h>
#include "../lib/vfiodev.h"
#include "../lib/rumphost.h"
#include "../lib/rpusb.h"
#include <pthread.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static int verbose;
extern int rumpns_rdusb_lat;                /* (rdusb.c: RDUSB_LAT=N, a debug count) */
extern int rumpns_rdusb_stream_seconds;     /* (rdusb.c, in the rump kernel) */

/* the first USB host controller in /dev/vfio that we can have */
static struct vfiodev *find_hc(const char **why)
{
    DIR *dir = opendir("/dev/vfio");
    struct dirent *e;
    struct vfiodev *d = 0;
    *why = "no USB controller in /dev/vfio";
    while (dir && !d && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "vfio"))
            continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/vfio/%s", e->d_name);
        const char *w;
        if (!(d = vfiodev_open(path, 0, &w))) {
            if (verbose)
                fprintf(stderr, "rumpusb: %s: %s: %s\n", path, w, strerror(errno));
            continue;
        }
        if (vfiodev_cfg_read32(d, 0x08) >> 16 != 0x0c03) {  /* (class: serial bus, USB) */
            vfiodev_close(d);
            d = 0;
        }
    }
    if (dir)
        closedir(dir);
    errno = d ? 0 : ENODEV;
    return d;
}

static void crashed(int sig)
{
    void *pc[32];
    int n = backtrace(pc, 32);
    char line[64];
    int k = snprintf(line, sizeof line, "rumpusb: signal %d at:", sig);
    (void)!write(2, line, (size_t)k);
    for (int i = 0; i < n; i++) {
        k = snprintf(line, sizeof line, " %p", pc[i]);
        (void)!write(2, line, (size_t)k);
    }
    (void)!write(2, "\n", 1);
    signal(sig, SIG_DFL);
    raise(sig);
}

/* ---- the socket server (route A) ---- */

/* rdusb.c's, in the rump kernel (called with the rump CPU: rump_schedule) */
int rumpns_rdusb_list(void *buf, size_t len, size_t *outlen);
int rumpns_rdusb_rescan_roots(void);
int rumpns_rdusb_open(uint32_t id);
void rumpns_rdusb_close(uint32_t id);
int rumpns_rdusb_set_config(uint32_t id, int value);
int rumpns_rdusb_get_config(uint32_t id, int *value);
int rumpns_rdusb_claim(uint32_t id, int ifno);
int rumpns_rdusb_set_alt(uint32_t id, int ifno, int alt);
int rumpns_rdusb_clear_halt(uint32_t id, int ep);
int rumpns_rdusb_reset(uint32_t id);
int rumpns_rdusb_submit(uint32_t id, uint64_t tag, int type, int ep, uint32_t len, uint32_t niso,
                        const uint32_t *isolens, const void *setup, const void *out, uint32_t flags);
int rumpns_rdusb_cancel(uint32_t id, int ep);
int rumpns_rdusb_cancel_one(uint32_t id, uint64_t tag, int ep);

#define NCLIENT 64
#define NFLIGHT 8192

struct client {
    int fd;                             /* -1: free */
    unsigned gen;
    int events;                         /* bound to a handle's transfers */
    int dev;                            /* its device (an OPEN's, or the bound handle's); -1 none */
};
static struct client clients[NCLIENT + 1];  /* [NCLIENT]: the kernel's link (/dev/usb-host) */
#define KCLIENT NCLIENT
static int kernel_fd = -1;
static volatile int devchange;          /* rdusb: a device came or went (the kernel told on the next wake) */
static unsigned char announced[64];     /* the kernel was told of rdusb id N */

/* a transfer under way: whose (client slot and generation) and its tag */
struct flight { int used, client; unsigned gen; uint64_t tag; };
static struct flight flights[NFLIGHT];
static int flight_next;

/* CANCEL: arg0 bit 0, the transfer with the client's tag alone (rdusb's
   tag is its flight); else everything on the endpoint */
static void cancel(uint32_t dev, int client, const struct rpusb_hdr *h)
{
    int one = -1;
    if (h->arg[0] & 1)
        for (int f = 0; f < NFLIGHT && one < 0; f++)
            if (flights[f].used && flights[f].client == client && flights[f].tag == h->tag)
                one = f;
    if (!(h->arg[0] & 1))
        rumpns_rdusb_cancel(dev, (int)h->arg[1]);
    else if (one >= 0)
        rumpns_rdusb_cancel_one(dev, (uint64_t)one, (int)h->arg[1]);
}

/* completions from NetBSD's side (its softint threads), for the server */
struct done { struct done *next; size_t len; struct rpusb_hdr h; };   /* (then h.len bytes) */
static pthread_mutex_t done_lock = PTHREAD_MUTEX_INITIALIZER;
static struct done *done_head, **done_tail = &done_head;
static int wake_fd[2];

/* rdusb.c's: a device attached or detached (NetBSD's thread: the server
   tells the kernel) */
void rumpcomp_rdusb_devchange(void)
{
    devchange = 1;
    char c = 1;
    if (wake_fd[1] > 0)
        (void)!write(wake_fd[1], &c, 1);
}

/* rdusb.c's completion (rumpcomp_: the name the rump kernel keeps) */
void rumpcomp_rdusb_complete(uint64_t tag, int status, uint32_t actual,
                             const uint32_t *iso, uint32_t niso, const void *data, uint32_t datalen)
{
    size_t isob = (size_t)niso * 2 * sizeof(uint32_t);
    struct done *d = malloc(sizeof *d + isob + datalen);
    if (!d)
        return;                         /* (the client's transfer never ends: its timeout will) */
    memset(&d->h, 0, sizeof d->h);
    d->h.magic = RPUSB_MAGIC;
    d->h.op = RPUSB_COMPLETE;
    d->h.tag = tag;
    d->h.status = status;
    d->h.arg[0] = actual;
    d->h.arg[3] = niso;
    d->h.len = (uint32_t)(isob + datalen);
    if (isob)
        memcpy((char *)(d + 1), iso, isob);
    if (datalen)
        memcpy((char *)(d + 1) + isob, data, datalen);
    d->next = 0;
    pthread_mutex_lock(&done_lock);
    *done_tail = d;
    done_tail = &d->next;
    pthread_mutex_unlock(&done_lock);
    char c = 1;
    (void)!write(wake_fd[1], &c, 1);
}

static int read_full(int fd, void *buf, size_t n)
{
    for (size_t got = 0; got < n;) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t n)
{
    for (size_t put = 0; put < n;) {
        ssize_t r = write(fd, (const char *)buf + put, n - put);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        put += (size_t)r;
    }
    return 0;
}

static int reply(int fd, const struct rpusb_hdr *rq, int status, uint32_t a0, const void *data, uint32_t len)
{
    struct rpusb_hdr h;
    memset(&h, 0, sizeof h);
    h.magic = RPUSB_MAGIC;
    h.op = rq->op;
    h.tag = rq->tag;
    h.status = status;
    h.arg[0] = a0;
    h.len = len;
    if (write_full(fd, &h, sizeof h) < 0 || (len && write_full(fd, data, len) < 0))
        return -1;
    return 0;
}

static void client_gone(int i)
{
    struct client *c = &clients[i];
    if (!c->events && c->dev >= 0) {    /* its device let go: its transfers end, its pipes close */
        rump_schedule();
        rumpns_rdusb_close((uint32_t)c->dev);
        rump_unschedule();
        for (int k = 0; k < NCLIENT; k++)      /* (the events connection bound to it: done too) */
            if (k != i && clients[k].fd >= 0 && clients[k].events && clients[k].dev == c->dev) {
                close(clients[k].fd);
                clients[k].fd = -1;
                clients[k].gen++;
            }
    }
    close(c->fd);
    c->fd = -1;
    c->gen++;
}

/* one message from client i; -1: it goes */
static int client_msg(int i)
{
    struct client *c = &clients[i];
    struct rpusb_hdr h;
    if (read_full(c->fd, &h, sizeof h) < 0 || h.magic != RPUSB_MAGIC || h.len > RPUSB_MAX_PAYLOAD)
        return -1;
    char *p = 0;
    if (h.len) {
        if (!(p = malloc(h.len)) || read_full(c->fd, p, h.len) < 0) {
            free(p);
            return -1;
        }
    }
    int r = 0, st = 0;
    uint32_t a0 = 0;
    if (c->events && h.op != RPUSB_SUBMIT && h.op != RPUSB_CANCEL)
        st = RPUSB_E_INVAL;
    else if (!c->events && h.op != RPUSB_LIST && h.op != RPUSB_OPEN && h.op != RPUSB_EVENTS && c->dev < 0)
        st = RPUSB_E_NODEV;
    else
        switch (h.op) {
        case RPUSB_LIST: {
            size_t need = 0, cap = 64 * 1024;
            char *b = 0;
            for (int t = 0; t < 3; t++) {
                free(b);
                if (!(b = malloc(cap))) {
                    st = RPUSB_E_NOMEM;
                    break;
                }
                rump_schedule();
                rumpns_rdusb_list(b, cap, &need);
                rump_unschedule();
                if (need <= cap)
                    break;
                cap = need;
            }
            r = reply(c->fd, &h, st, 0, b, st ? 0 : (uint32_t)need);
            free(b);
            free(p);
            return r;
        }
        case RPUSB_OPEN:
            if (c->dev >= 0) {
                st = RPUSB_E_BUSY;
                break;
            }
            rump_schedule();
            st = rumpns_rdusb_open(h.arg[0]);
            rump_unschedule();
            if (!st) {
                c->dev = (int)h.arg[0];
                a0 = h.arg[0];          /* (the handle: the device's id, one opener at a time) */
            }
            break;
        case RPUSB_CLOSE:
            rump_schedule();
            rumpns_rdusb_close((uint32_t)c->dev);
            rump_unschedule();
            c->dev = -1;
            break;
        case RPUSB_EVENTS: {
            int owner = -1;             /* (the handle must be open, by a request connection) */
            for (int k = 0; k < NCLIENT; k++)
                if (clients[k].fd >= 0 && !clients[k].events && clients[k].dev == (int)h.arg[0])
                    owner = k;
            if (owner < 0 || c->dev >= 0)
                st = RPUSB_E_NODEV;
            else {
                c->events = 1;
                c->dev = (int)h.arg[0];
            }
            break;
        }
        case RPUSB_SET_CONFIG:
            rump_schedule();
            st = rumpns_rdusb_set_config((uint32_t)c->dev, (int)h.arg[0]);
            rump_unschedule();
            break;
        case RPUSB_GET_CONFIG: {
            int v = 0;
            rump_schedule();
            st = rumpns_rdusb_get_config((uint32_t)c->dev, &v);
            rump_unschedule();
            a0 = (uint32_t)v;
            break;
        }
        case RPUSB_CLAIM:
            rump_schedule();
            st = rumpns_rdusb_claim((uint32_t)c->dev, (int)h.arg[0]);
            rump_unschedule();
            break;
        case RPUSB_RELEASE:
            break;
        case RPUSB_SET_ALT:
            rump_schedule();
            st = rumpns_rdusb_set_alt((uint32_t)c->dev, (int)h.arg[0], (int)h.arg[1]);
            rump_unschedule();
            break;
        case RPUSB_CLEAR_HALT:
            rump_schedule();
            st = rumpns_rdusb_clear_halt((uint32_t)c->dev, (int)h.arg[0]);
            rump_unschedule();
            break;
        case RPUSB_RESET:
            rump_schedule();
            st = rumpns_rdusb_reset((uint32_t)c->dev);
            rump_unschedule();
            break;
        case RPUSB_SUBMIT: {
            uint32_t type = h.arg[0], ep = h.arg[1], len = h.arg[2], niso = h.arg[3];
            size_t isob = (size_t)niso * sizeof(uint32_t);
            int in = type == RPUSB_T_CONTROL ? h.len >= 8 && ((uint8_t *)p)[0] & 0x80 : (ep & 0x80) != 0;
            size_t need = isob + (type == RPUSB_T_CONTROL ? 8 : 0) + (in ? 0 : len);
            if (niso > RPUSB_MAX_ISO || h.len < need) {
                st = RPUSB_E_INVAL;
                break;
            }
            int f = -1;
            for (int k = 0; k < NFLIGHT; k++) {
                int j = (flight_next + k) % NFLIGHT;
                if (!flights[j].used) {
                    f = j;
                    break;
                }
            }
            if (f < 0) {
                st = RPUSB_E_BUSY;
                break;
            }
            flight_next = (f + 1) % NFLIGHT;
            flights[f] = (struct flight){ 1, i, c->gen, h.tag };
            const char *setup = type == RPUSB_T_CONTROL ? p + isob : 0;
            const char *out = in ? 0 : p + isob + (type == RPUSB_T_CONTROL ? 8 : 0);
            rump_schedule();
            st = rumpns_rdusb_submit((uint32_t)c->dev, (uint64_t)f, (int)type, (int)ep, len, niso,
                                     (const uint32_t *)p, setup, out, h.arg[4]);
            rump_unschedule();
            if (st)
                flights[f].used = 0;
            else {
                free(p);
                return 0;               /* (its COMPLETE answers it) */
            }
            break;
        }
        case RPUSB_CANCEL:
            rump_schedule();
            cancel((uint32_t)c->dev, i, &h);
            rump_unschedule();
            free(p);
            return 0;
        default:
            st = RPUSB_E_INVAL;
        }
    free(p);
    if (h.op == RPUSB_SUBMIT) {         /* refused: its COMPLETE now, with the reason */
        struct rpusb_hdr d;
        memset(&d, 0, sizeof d);
        d.magic = RPUSB_MAGIC;
        d.op = RPUSB_COMPLETE;
        d.tag = h.tag;
        d.status = st;
        return write_full(c->fd, &d, sizeof d);
    }
    return reply(c->fd, &h, st, a0, 0, 0);
}

/* ---- the kernel's link: /dev/usb-host (route B, kernel/dev/usbfs.c) ---- */

/* the kernel told of the devices there are now: ADD the new, REMOVE the gone */
static void announce(void)
{
    devchange = 0;
    if (kernel_fd < 0)
        return;
    size_t need = 0, cap = 64 * 1024;
    char *b = malloc(cap);
    if (!b)
        return;
    rump_schedule();
    rumpns_rdusb_list(b, cap, &need);
    rump_unschedule();
    if (need > cap)
        need = cap;                     /* (the records that fit: the rest on the next change) */
    unsigned char now[64] = { 0 };
    for (size_t off = 0; off + sizeof(struct rpusb_dev) <= need;) {
        struct rpusb_dev d;
        memcpy(&d, b + off, sizeof d);
        size_t rl = sizeof d + d.desclen + d.strlen[0] + d.strlen[1] + d.strlen[2];
        if (off + rl > need || d.id >= 64)
            break;
        now[d.id] = 1;
        if (!announced[d.id]) {
            char *m = malloc(sizeof(struct rpusb_hdr) + rl);
            if (m) {
                struct rpusb_hdr h = { .magic = RPUSB_MAGIC, .op = RPUSB_ADD, .len = (uint32_t)rl };
                h.arg[0] = d.id;
                memcpy(m, &h, sizeof h);
                memcpy(m + sizeof h, b + off, rl);
                if (write(kernel_fd, m, sizeof h + rl) == (ssize_t)(sizeof h + rl))
                    announced[d.id] = 1;
                else
                    fprintf(stderr, "rumpusb: /dev/usb-host: ADD %u: %s\n", d.id, strerror(errno));
                free(m);
            }
        }
        off += rl;
    }
    for (int i = 0; i < 64; i++)
        if (announced[i] && !now[i]) {
            struct rpusb_hdr h = { .magic = RPUSB_MAGIC, .op = RPUSB_REMOVE };
            h.arg[0] = (uint32_t)i;
            (void)!write(kernel_fd, &h, sizeof h);
            announced[i] = 0;
        }
    free(b);
}

/* one request from the kernel (the device in arg5; its tag the kernel's) */
static int kernel_msg(void)
{
    static char *buf;
    if (!buf && !(buf = malloc(RPUSB_HOST_MAX)))
        return -1;
    ssize_t n = read(kernel_fd, buf, RPUSB_HOST_MAX);
    if (n < 0)
        return errno == EINTR || errno == EAGAIN ? 0 : -1;
    struct rpusb_hdr h;
    if ((size_t)n < sizeof h)
        return -1;
    memcpy(&h, buf, sizeof h);
    if (h.magic != RPUSB_MAGIC || h.len != (size_t)n - sizeof h)
        return 0;
    char *p = buf + sizeof h;
    uint32_t dev = h.arg[5];
    int st = 0, answer = 1;
    rump_schedule();
    switch (h.op) {
    case RPUSB_OPEN: st = rumpns_rdusb_open(dev); break;
    case RPUSB_CLOSE: rumpns_rdusb_close(dev); answer = 0; break;
    case RPUSB_SET_CONFIG: st = rumpns_rdusb_set_config(dev, (int)h.arg[0]); break;
    case RPUSB_CLAIM: st = rumpns_rdusb_claim(dev, (int)h.arg[0]); break;
    case RPUSB_SET_ALT: st = rumpns_rdusb_set_alt(dev, (int)h.arg[0], (int)h.arg[1]); break;
    case RPUSB_CLEAR_HALT: st = rumpns_rdusb_clear_halt(dev, (int)h.arg[0]); break;
    case RPUSB_RESET: st = rumpns_rdusb_reset(dev); break;
    case RPUSB_CANCEL: cancel(dev, KCLIENT, &h); answer = 0; break;
    case RPUSB_SUBMIT: {
        answer = 0;
        uint32_t type = h.arg[0], ep = h.arg[1], len = h.arg[2], niso = h.arg[3];
        size_t isob = (size_t)niso * 4, sl = type == RPUSB_T_CONTROL ? 8 : 0;
        int in = type == RPUSB_T_CONTROL ? h.len >= isob + 8 && ((uint8_t *)p)[isob] & 0x80 : (ep & 0x80) != 0;
        int f = -1;
        if (niso <= RPUSB_MAX_ISO && h.len >= isob + sl + (in ? 0 : len))
            for (int k = 0; k < NFLIGHT && f < 0; k++) {
                int j = (flight_next + k) % NFLIGHT;
                if (!flights[j].used)
                    f = j;
            }
        if (f < 0) {
            st = niso > RPUSB_MAX_ISO ? RPUSB_E_INVAL : RPUSB_E_BUSY;
        } else {
            flight_next = (f + 1) % NFLIGHT;
            flights[f] = (struct flight){ 1, KCLIENT, clients[KCLIENT].gen, h.tag };
            st = rumpns_rdusb_submit(dev, (uint64_t)f, (int)type, (int)ep, len, niso, (const uint32_t *)p,
                                     sl ? p + isob : 0, in ? 0 : p + isob + sl, h.arg[4]);
            if (st)
                flights[f].used = 0;
        }
        if (st) {                       /* refused: its end now, with the reason */
            rump_unschedule();
            struct rpusb_hdr d = { .magic = RPUSB_MAGIC, .op = RPUSB_COMPLETE, .status = st, .tag = h.tag };
            (void)!write(kernel_fd, &d, sizeof d);
            return 0;
        }
        break;
    }
    default: st = RPUSB_E_INVAL;
    }
    rump_unschedule();
    if (answer) {
        struct rpusb_hdr r = { .magic = RPUSB_MAGIC, .op = h.op, .status = st, .tag = h.tag };
        (void)!write(kernel_fd, &r, sizeof r);
    }
    return 0;
}

/* the completions queued: each to its client, if it is still there */
static void send_done(void)
{
    char drain[256];
    while (read(wake_fd[0], drain, sizeof drain) > 0)
        ;
    if (devchange)
        announce();
    pthread_mutex_lock(&done_lock);
    struct done *d = done_head;
    done_head = 0;
    done_tail = &done_head;
    pthread_mutex_unlock(&done_lock);
    while (d) {
        struct done *next = d->next;
        uint64_t f = d->h.tag;
        if (f < NFLIGHT && flights[f].used) {
            struct flight *fl = &flights[f];
            struct client *c = &clients[fl->client];
            d->h.tag = fl->tag;
            fl->used = 0;
            if (fl->client == KCLIENT) {
                if (c->fd >= 0)         /* (one message, one write: the kernel's link) */
                    (void)!write(c->fd, &d->h, sizeof d->h + d->h.len);
            } else if (c->fd >= 0 && c->gen == fl->gen && write_full(c->fd, &d->h, sizeof d->h + d->h.len) < 0)
                client_gone(fl->client);
        }
        free(d);
        d = next;
    }
}

static void *server(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        struct pollfd pf[NCLIENT + 3];
        int map[NCLIENT + 3], n = 0;
        if (ls >= 0) {
            pf[n] = (struct pollfd){ ls, POLLIN, 0 };
            map[n++] = -1;
        }
        if (kernel_fd >= 0) {
            pf[n] = (struct pollfd){ kernel_fd, POLLIN, 0 };
            map[n++] = -3;
        }
        pf[n] = (struct pollfd){ wake_fd[0], POLLIN, 0 };
        map[n++] = -2;
        for (int i = 0; i < NCLIENT; i++)
            if (clients[i].fd >= 0) {
                pf[n] = (struct pollfd){ clients[i].fd, POLLIN, 0 };
                map[n++] = i;
            }
        if (poll(pf, (nfds_t)n, -1) < 0) {
            if (errno == EINTR)
                continue;
            perror("rumpusb: poll");
            return 0;
        }
        for (int k = 0; k < n; k++) {
            if (!pf[k].revents)
                continue;
            if (map[k] == -1) {
                int fd = accept4(ls, 0, 0, SOCK_CLOEXEC);
                int slot = -1;
                for (int i = 0; i < NCLIENT && slot < 0; i++)
                    if (clients[i].fd < 0)
                        slot = i;
                if (fd >= 0 && slot < 0)
                    close(fd);
                else if (fd >= 0)
                    clients[slot] = (struct client){ fd, clients[slot].gen, 0, -1 };
            } else if (map[k] == -2)
                send_done();
            else if (map[k] == -3) {
                if (kernel_msg() < 0) {
                    perror("rumpusb: /dev/usb-host");
                    close(kernel_fd);
                    kernel_fd = clients[KCLIENT].fd = -1;
                }
            }
            else if (clients[map[k]].fd == pf[k].fd && client_msg(map[k]) < 0)
                client_gone(map[k]);
        }
    }
}

/* path: the socket (0: none); kernel: /dev/usb-host too, if it is there */
static int serve(const char *path, mode_t mode, int kernel)
{
    for (int i = 0; i <= NCLIENT; i++)
        clients[i].fd = -1;
    if (pipe2(wake_fd, O_CLOEXEC | O_NONBLOCK) < 0)
        return -1;
    if (kernel) {
        kernel_fd = open("/dev/usb-host", O_RDWR | O_CLOEXEC);
        if (kernel_fd >= 0) {
            clients[KCLIENT] = (struct client){ kernel_fd, 0, 1, -1 };
            announce();
            printf("rumpusb: serving /dev/bus/usb (the kernel's usbfs)\n");
        } else if (errno != ENOENT)
            fprintf(stderr, "rumpusb: /dev/usb-host: %s\n", strerror(errno));
    }
    if (!path) {
        pthread_t t;
        if (kernel_fd < 0 || pthread_create(&t, 0, server, (void *)(intptr_t)-1) != 0)
            return -1;
        return 0;
    }
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    unlink(path);
    mode_t was = umask(0777);           /* (no moment where others may connect) */
    int r = ls < 0 ? -1 : bind(ls, (struct sockaddr *)&a, sizeof a);
    umask(was);
    if (r < 0 || chmod(path, mode) < 0 || listen(ls, 16) < 0) {
        fprintf(stderr, "rumpusb: %s: %s\n", path, strerror(errno));
        return -1;
    }
    pthread_t t;
    if (pthread_create(&t, 0, server, (void *)(intptr_t)ls) != 0)
        return -1;
    printf("rumpusb: serving %s (mode %03o)\n", path, (unsigned)mode);
    return 0;
}

/* an xHCI's first interrupter: an interrupt at most every us
   microseconds (IMOD's interval, 250 ns units; its counter left 0) */
static void xhci_moderation(struct vfiodev *d, int us)
{
    uint64_t size;
    volatile uint8_t *bar = vfiodev_bar(d, 0, &size);
    if (!bar || size < 0x20)
        return;
    uint32_t rts = *(volatile uint32_t *)(bar + 0x18) & ~0x1Fu;     /* RTSOFF */
    if (rts + 0x28 > size)
        return;
    volatile uint32_t *imod = (volatile uint32_t *)(bar + rts + 0x24);  /* IMOD(0) */
    uint32_t was = *imod & 0xFFFF, want = (uint32_t)us * 4 > 0xFFFF ? 0xFFFF : (uint32_t)us * 4;
    *imod = want;
    printf("rumpusb: interrupt moderation %u us (NetBSD's: %u us)\n", want / 4, was / 4);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    rumphost_who = "rumpusb";
    signal(SIGSEGV, crashed);
    signal(SIGBUS, crashed);
    const char *sock = RPUSB_SOCKET;
    mode_t mode = 0600;
    int kernel = 1, imod_us = 40;
    for (int c; (c = getopt(argc, argv, "vs:S:m:Ki:")) != -1;)
        switch (c) {
        case 'v': verbose = 1; break;
        case 's': rumpns_rdusb_stream_seconds = atoi(optarg); break;
        case 'S': sock = optarg; break;
        case 'm': mode = (mode_t)strtoul(optarg, 0, 8) & 0777; break;
        case 'K': kernel = 0; break;
        case 'i': imod_us = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: rumpusb [-v] [-s SECONDS] [-S SOCKET] [-m MODE] [-K] [-i USEC] [GROUP]\n");
            return 2;
        }
    const char *why = "";
    struct vfiodev *d = optind < argc ? vfiodev_open(argv[optind], 0, &why) : find_hc(&why);
    if (!d) {
        fprintf(stderr, "rumpusb: %s: %s\n", why, strerror(errno));
        return 1;
    }
    rumphost_gate = d;
    uint32_t id = vfiodev_cfg_read32(d, 0);
    if (vfiodev_irq_single(d) < 0) {
        fprintf(stderr, "rumpusb: %s has neither MSI nor its interrupt pin\n", vfiodev_name(d));
        return 1;
    }
    vfiodev_bus_master(d, 1);
    if (getenv("RDUSB_LAT"))
        rumpns_rdusb_lat = atoi(getenv("RDUSB_LAT"));
    if (!getenv("RUMP_MEMLIMIT"))
        setenv("RUMP_MEMLIMIT", "40m", 1);
    if (!getenv("RUMP_VERBOSE"))
        setenv("RUMP_VERBOSE", "1", 1);     /* (the attach messages: what was found) */
    if (!getenv("RUMP_NCPU"))
        setenv("RUMP_NCPU", "1", 1);
    printf("rumpusb: %04x:%04x at %s\n", id & 0xFFFF, id >> 16, vfiodev_name(d));
    int e = rump_init();
    if (e) {
        fprintf(stderr, "rumpusb: rump_init: %d\n", e);
        return 1;
    }
    if (imod_us > 0 && vfiodev_cfg_read32(d, 8) >> 8 == 0x0C0330)
        xhci_moderation(d, imod_us);
    rump_schedule();
    rumpns_rdusb_rescan_roots();        /* (a restart's devices, still connected: rdusb.c) */
    rump_unschedule();
    printf("rumpusb: up\n");
    if ((strcmp(sock, "-") != 0 || kernel) && serve(strcmp(sock, "-") ? sock : 0, mode, kernel) < 0)
        return 1;
    for (;;)
        pause();
}
