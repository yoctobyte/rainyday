/* usb: see usb.h; what is common to every controller kind. */
#define _GNU_SOURCE
#include "usbhc.h"
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

long long usbhc_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int is_dwc2(struct vfiodev *d)
{
    const char *k = vfiodev_compatible(d);
    return !strcmp(k, "brcm,bcm2835-usb") || !strcmp(k, "snps,dwc2");
}

int usbhc_is_usb(struct vfiodev *d)
{
    if (*vfiodev_compatible(d))
        return is_dwc2(d);
    uint32_t class = vfiodev_cfg_read32(d, 8) >> 8;
    return class == 0x0C0330 || class == 0x0C0320 || class == 0x0C0310 || class == 0x0C0300;
}

struct usbhc *usbhc_open(struct vfiodev *d, const struct usb_ops *ops, const char **why)
{
    if (is_dwc2(d))
        return dwc2_open(d, ops, why);
    uint32_t class = vfiodev_cfg_read32(d, 8) >> 8;
    if (class == 0x0C0330)
        return xhci_open(d, ops, why);
    if (class == 0x0C0320)
        return ehci_open(d, ops, why);
    if (class == 0x0C0310)
        return ohci_open(d, ops, why);
    if (class == 0x0C0300)
        return uhci_open(d, ops, why);
    if (why)
        *why = "not a USB controller this drives (xHCI, EHCI, OHCI, UHCI or DWC2)";
    errno = ENODEV;
    return 0;
}

const char *usbhc_kind(struct usbhc *h) { return h->ops->kind; }
int usbhc_run(struct usbhc *h, int ms) { return h->ops->run(h, ms); }
int usbhc_fd(struct usbhc *h) { return h->ops->fd(h); }

int usbhc_fds(struct usbhc *h, struct pollfd *p, int max)
{
    if (h->ops->fds)
        return h->ops->fds(h, p, max);
    int fd = h->ops->fd(h);
    if (fd < 0 || max < 1)
        return 0;
    p[0].fd = fd;
    p[0].events = POLLIN;
    p[0].revents = 0;
    return 1;
}
void usbhc_stop(struct usbhc *h) { h->ops->stop(h); }

const uint8_t *usbdev_device_desc(struct usbdev *u) { return u->dev; }
const uint8_t *usbdev_config_desc(struct usbdev *u, int *len)
{
    *len = u->config_len;
    return u->config;
}
int usbdev_port(struct usbdev *u) { return u->port; }
int usbdev_kernel_fd(struct usbdev *u) { return u->ops->kernel_fd ? u->ops->kernel_fd(u) : -1; }
int usbdev_speed(struct usbdev *u) { return u->speed; }
void usbdev_set_priv(struct usbdev *u, void *p) { u->priv = p; }
void *usbdev_priv(struct usbdev *u) { return u->priv; }

int usbdev_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    return u->ops->control(u, type, req, value, index, data, len);
}
int usbdev_interrupt_in(struct usbdev *u, const uint8_t *ep_desc) { return u->ops->interrupt_in(u, ep_desc); }
int usbdev_bulk_open(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion)
{
    return u->ops->bulk_open(u, ep_desc, companion);
}
int usbdev_bulk_in_stream(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion, int len)
{
    if (!u->ops->bulk_in_stream) {
        errno = ENOSYS;
        return -1;
    }
    return u->ops->bulk_in_stream(u, ep_desc, companion, len);
}
int usbdev_set_interface(struct usbdev *u, int ifno, int alt)
{
    if (!u->ops->set_interface) {
        errno = ENOSYS;
        return -1;
    }
    return u->ops->set_interface(u, ifno, alt);
}
int usbdev_iso_in_stream(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs)
{
    if (!u->ops->iso_in_stream) {
        errno = ENOSYS;
        return -1;
    }
    return u->ops->iso_in_stream(u, ep_desc, npk, nurbs);
}
int usbdev_stream_stop(struct usbdev *u, int addr)
{
    if (!u->ops->stream_stop) {
        errno = ENOSYS;
        return -1;
    }
    return u->ops->stream_stop(u, addr);
}
int usbdev_iso_out_stream(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs, usb_iso_fill fill, void *arg)
{
    if (!u->ops->iso_out_stream) {
        errno = ENOSYS;
        return -1;
    }
    return u->ops->iso_out_stream(u, ep_desc, npk, nurbs, fill, arg);
}
long usbdev_iso_errors(struct usbdev *u)
{
    return u->ops->iso_errors ? u->ops->iso_errors(u) : 0;
}
int usbdev_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{
    return u->ops->bulk(u, addr, buf, len, ms, stalled);
}
int usbdev_clear_halt(struct usbdev *u, int addr) { return u->ops->clear_halt(u, addr); }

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

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

void usbdev_link(struct usbhc *h, struct usbdev *u, struct usbdev *hub, int port, int speed)
{
    u->hc = h;
    u->port = port;
    u->speed = speed;
    u->parent = hub;
    if (hub) {
        hub->child[port] = u;
        u->depth = hub->depth + 1;
    } else {
        h->root[port] = u;
    }
}

void usbdev_unlink(struct usbdev *u)
{
    struct usbhc *h = u->hc;
    for (int i = 1; i <= USB_HUB_PORTS; i++)    /* a hub's devices go first */
        if (u->child[i])
            h->ops->dev_free(h, u->child[i]);
    if (h->cb->detach && !u->hub_ports && u->config)
        h->cb->detach(h, u);
    if (u->parent)
        u->parent->child[u->port] = 0;
    else if (h->root[u->port] == u)
        h->root[u->port] = 0;
    free(u->config);
    u->config = 0;
}

void usbhc_report(struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    struct usbhc *h = u->hc;
    if (u->hub_ports && ep == u->hub_ep) {      /* a hub: which ports changed */
        for (int i = 0; i < len && i < 4; i++)
            u->hub_changed |= (uint32_t)buf[i] << (8 * i);
        h->hub_work = 1;
    } else if (h->cb->report && len > 0) {
        h->cb->report(h, u, ep, buf, len);
    }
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
static void hub_port(struct usbhc *x, struct usbdev *h, int port)
{
    uint16_t st, ch;
    if (hub_port_status(h, port, &st, &ch) < 0)
        return;
    for (int f = 0; f < 5; f++)
        if (ch & (1 << f))
            hub_feature(h, 0, C_PORT_CONNECTION + f, port);
    if (!(st & 1)) {
        if (h->child[port])
            x->ops->dev_free(x, h->child[port]);
        return;
    }
    if (h->child[port] && !(ch & 1))
        return;                         /* (the same device) */
    if (h->child[port])
        x->ops->dev_free(x, h->child[port]);    /* (a new one in its place) */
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
    x->ops->dev_new(x, h, port, speed);
}

/* a hub enumerated: its descriptor, its status endpoint, its ports powered */
static void hub_setup(struct usbdev *u)
{
    uint8_t d[16];
    memset(d, 0, sizeof d);
    if (usbdev_control(u, 0xA0, 6, 0x2900, 0, d, 9) < 0 || d[1] != 0x29) {     /* hub descriptor */
        fprintf(stderr, "usb: port %d: a hub without its descriptor\n", u->port);
        return;
    }
    u->hub_ports = d[2] > USB_HUB_PORTS ? USB_HUB_PORTS : d[2];
    u->hub_tt = (d[3] >> 5) & 3;
    const uint8_t *c = u->config;
    for (int at = 0; at + 2 <= u->config_len && c[at] >= 2 && at + c[at] <= u->config_len; at += c[at])
        if (c[at + 1] == 5 && c[at] >= 7 && (c[at + 2] & 0x80) && (c[at + 3] & 3) == 3) {
            /* (a whole endpoint descriptor, within the configuration: 0038) */
            u->hub_ep = c[at + 2];
            if (usbdev_interrupt_in(u, c + at) < 0) {
                fprintf(stderr, "usb: port %d: the hub's status endpoint\n", u->port);
                return;
            }
            break;
        }
    for (int p = 1; p <= u->hub_ports; p++)
        hub_feature(u, 1, PORT_POWER, p);
    msleep(2 * d[5] + 20);              /* power on to power good */
    u->hub_changed = ~0u;               /* look at every port once */
    u->hc->hub_work = 1;
}

static void scan_hub(struct usbhc *h, struct usbdev *u)
{
    if (!u || !u->hub_ports)
        return;
    uint32_t bits = u->hub_changed;
    u->hub_changed = 0;
    for (int p = 1; p <= u->hub_ports; p++)
        if (bits & (1u << p))
            hub_port(h, u, p);
    for (int p = 1; p <= u->hub_ports; p++)
        scan_hub(h, u->child[p]);
}

void usbhc_hubs(struct usbhc *h)
{
    while (h->hub_work) {
        h->hub_work = 0;
        for (int p = 1; p <= USB_ROOT_PORTS; p++)
            scan_hub(h, h->root[p]);
    }
}

/* configuration index's whole descriptor (malloc'd), and its length */
static uint8_t *read_config(struct usbdev *u, int index, int *len)
{
    uint8_t head[9];
    if (usbdev_control(u, 0x80, 6, 0x200 | index, 0, head, 9) < 0)
        return 0;
    int n = head[2] | head[3] << 8;
    uint8_t *c;
    if (n < 9 || n > 4096 || !(c = calloc(1, (size_t)n)))     /* (a short answer leaves zeros) */
        return 0;
    if (usbdev_control(u, 0x80, 6, 0x200 | index, 0, c, n) < 0) {
        free(c);
        return 0;
    }
    *len = n;
    return c;
}

/* one a standard class driver is less likely to take: its first interface
   vendor-specific (0xFF), or RNDIS (class 2/2/0xFF, or 0xE0/1/3), which
   devices with an ECM configuration as well list first, for Windows */
static int second_choice(const uint8_t *c, int len)
{
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at])
        if (c[at + 1] == 4 && c[at] >= 9) {
            const uint8_t *i = c + at;
            return i[5] == 0xFF || (i[5] == 2 && i[6] == 2 && i[7] == 0xFF) ||
                   (i[5] == 0xE0 && i[6] == 1 && i[7] == 3);
        }
    return 0;
}

int usbdev_enumerate(struct usbdev *u)
{
    if (usbdev_control(u, 0x80, 6, 0x100, 0, u->dev, 18) < 0)
        return -1;
    /* the configuration: the first one not a second choice, else the first
       (a USB network adapter's ECM one rather than its vendor's or RNDIS) */
    int len = 0, n = u->dev[17] ? u->dev[17] : 1;
    for (int i = 0; i < n && i < 8; i++) {
        int l;
        uint8_t *c = read_config(u, i, &l);
        if (!c)
            continue;
        if (!u->config || (second_choice(u->config, len) && !second_choice(c, l))) {
            free(u->config);
            u->config = c;
            len = l;
        } else {
            free(c);
        }
        if (!second_choice(u->config, len))
            break;
    }
    if (!u->config)
        return -1;
    u->config_len = len;
    if (usbdev_control(u, 0, 9, u->config[5], 0, 0, 0) < 0) {
        free(u->config);                /* (SET_CONFIGURATION) */
        u->config = 0;
        return -1;
    }
    if (u->dev[4] == 9)                 /* a hub */
        hub_setup(u);
    else if (u->hc->cb->attach)
        u->hc->cb->attach(u->hc, u);
    return 0;
}
