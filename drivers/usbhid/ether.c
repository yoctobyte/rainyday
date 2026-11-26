/* ether: see ether.h. Written from the USB Communications Class
   specification (CDC 1.2) and its Ethernet Control Model subclass (ECM
   1.2): the communication interface (class 2, subclass 6) with its
   functional descriptors (Union: the data interface; Ethernet Networking:
   the MAC address's string, the largest frame) and its notification
   endpoint (NETWORK_CONNECTION: the link); the data interface (class 10),
   whose second alternate setting has the bulk pair; each Ethernet frame
   (no FCS) one bulk transfer, ended by a short packet (a zero-length one
   after a frame of whole packets); SET_ETHERNET_PACKET_FILTER.
   The interface takes the adapter's own address, as on Linux (the adapter
   passes only frames for it, and broadcasts and multicasts). */
#define _GNU_SOURCE
#include "ether.h"
#include "../lib/nbdkeeper.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define FRAME_MAX 1514                  /* an Ethernet frame without its FCS */
#define RX_LEN 2048                     /* a transfer in: a frame, rounded to whole packets */
#define TUNSETCARRIER_ 0x400454e2UL     /* _IOW('T', 226, int) */

/* SET_ETHERNET_PACKET_FILTER's bits: all multicast, directed, broadcast */
#define FILTER (1 << 1 | 1 << 2 | 1 << 3)

struct adapter {
    struct usbdev *u;
    int ctl_if, data_if, alt;
    int ep_in, ep_out, ep_notify, mps_out;
    int fd;                             /* the TAP */
    uint8_t mac[6];
    char name[16];
    uint64_t tx_fail;
    int link;                           /* as last notified: 1 up, 0 down, -1 not yet */
};

static struct adapter *adapters[ETHER_MAX];

static struct adapter *by_dev(struct usbdev *u)
{
    for (int i = 0; i < ETHER_MAX; i++)
        if (adapters[i] && adapters[i]->u == u)
            return adapters[i];
    return 0;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* the MAC address's string: twelve hex digits */
static int read_mac(struct usbdev *u, int index, uint8_t *mac)
{
    char s[32];
    if (usbdev_string(u, index, s, sizeof s) != 12)
        return -1;
    for (int i = 0; i < 6; i++) {
        int h = hexval(s[2 * i]), l = hexval(s[2 * i + 1]);
        if (h < 0 || l < 0)
            return -1;
        mac[i] = (uint8_t)(h << 4 | l);
    }
    return mac[0] & 1 ? -1 : 0;         /* (a unicast address) */
}

int ether_attach(struct usbdev *u)
{
    int len;
    const uint8_t *c = usbdev_config_desc(u, &len);
    int ctl_if = -1, data_if = -1, imac = 0, in_ctl = 0;
    const uint8_t *notify = 0;
    /* the communication interface, its functional descriptors and notification endpoint */
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4 && p[0] >= 9) {
            in_ctl = ctl_if < 0 && p[5] == 2 && p[6] == 6;
            if (in_ctl)
                ctl_if = p[2];
            else if (ctl_if >= 0)
                break;                  /* (past it) */
        } else if (in_ctl && p[1] == 0x24 && p[0] >= 5 && p[2] == 6) {
            data_if = p[4];             /* Union: the first subordinate */
        } else if (in_ctl && p[1] == 0x24 && p[0] >= 13 && p[2] == 0x0F) {
            imac = p[3];                /* Ethernet Networking */
        } else if (in_ctl && p[1] == 5 && p[0] >= 7 && (p[2] & 0x80) && (p[3] & 3) == 3) {
            notify = p;
        }
    }
    if (ctl_if < 0 || data_if < 0 || !imac)
        return 0;
    /* the data interface's setting with the bulk pair (and SuperSpeed companions) */
    const uint8_t *in = 0, *out = 0, *in_c = 0, *out_c = 0, *last = 0;
    int alt = -1, in_data = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4 && p[0] >= 9) {
            if (in && out)
                break;
            in_data = p[2] == data_if && p[5] == 0x0A && p[4] >= 2;
            if (in_data)
                alt = p[3];
            in = out = in_c = out_c = last = 0;
        } else if (in_data && p[1] == 5 && p[0] >= 7 && (p[3] & 3) == 2) {
            last = p;
            if (p[2] & 0x80)
                in = p;
            else
                out = p;
        } else if (in_data && p[1] == 0x30 && p[0] >= 6 && last) {
            if (last == in)
                in_c = p;
            else
                out_c = p;
        }
    }
    if (!in || !out || alt < 0)
        return 0;
    int slot = -1;
    for (int i = 0; i < ETHER_MAX && slot < 0; i++)
        if (!adapters[i])
            slot = i;
    struct adapter *a = slot < 0 ? 0 : calloc(1, sizeof *a);
    if (!a)
        return 0;
    a->u = u;
    a->ctl_if = ctl_if;
    a->data_if = data_if;
    a->alt = alt;
    a->ep_in = in[2];
    a->ep_out = out[2];
    a->ep_notify = notify ? notify[2] : -1;
    a->mps_out = (out[4] | out[5] << 8) & 0x7FF;
    a->fd = -1;
    a->link = -1;
    const char *why = 0;
    if (read_mac(u, imac, a->mac) < 0)
        why = "no MAC address";
    /* the data interface reset (setting 0), then the one that moves frames */
    else if (usbdev_control(u, 0x01, 0x0B, 0, data_if, 0, 0) < 0 || usbdev_control(u, 0x01, 0x0B, alt, data_if, 0, 0) < 0)
        why = "SET_INTERFACE failed";
    else if (usbdev_bulk_open(u, out, out_c) < 0)
        why = "its bulk-OUT endpoint";
    else if (usbdev_bulk_in_stream(u, in, in_c, RX_LEN) < 0)
        why = errno == ENOSYS ? "receiving needs an xHCI controller so far" : "its bulk-IN endpoint";
    if (why) {
        fprintf(stderr, "usbhid: port %d: a network adapter (CDC-ECM): %s\n", usbdev_port(u), why);
        free(a);
        return 0;
    }
    usbdev_control(u, 0x21, 0x43, FILTER, ctl_if, 0, 0);       /* (optional: refused is fine) */
    if (notify)
        usbdev_interrupt_in(u, notify);
    int fd = nbdkeeper_tap("eth%d", a->mac, a->name);
    if (fd < 0) {
        fprintf(stderr, "usbhid: port %d: a network adapter: no interface: %s\n", usbdev_port(u), strerror(-fd));
        free(a);
        return 0;
    }
    a->fd = fd;
    adapters[slot] = a;
    printf("usbhid: port %d: network adapter (CDC-ECM) %02x:%02x:%02x:%02x:%02x:%02x, %s\n", usbdev_port(u),
           a->mac[0], a->mac[1], a->mac[2], a->mac[3], a->mac[4], a->mac[5], a->name);
    return 1;
}

void ether_detach(struct usbdev *u)
{
    for (int i = 0; i < ETHER_MAX; i++)
        if (adapters[i] && adapters[i]->u == u) {
            printf("usbhid: port %d: %s gone\n", usbdev_port(u), adapters[i]->name);
            close(adapters[i]->fd);     /* (the interface goes with it) */
            free(adapters[i]);
            adapters[i] = 0;
        }
}

int ether_report(struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    struct adapter *a = by_dev(u);
    if (!a)
        return 0;
    if (ep == a->ep_in) {
        if (len >= 14 && len <= FRAME_MAX && write(a->fd, buf, (size_t)len) < 0 && errno != EAGAIN)
            fprintf(stderr, "usbhid: %s: a frame in: %s\n", a->name, strerror(errno));
        return 1;
    }
    if (ep == a->ep_notify) {
        /* bmRequestType 0xA1, NETWORK_CONNECTION (0): wValue 1 connected */
        if (len >= 8 && buf[0] == 0xA1 && buf[1] == 0x00) {
            int on = buf[2] != 0;
            if (on != a->link) {        /* (some say it again and again) */
                ioctl(a->fd, TUNSETCARRIER_, &on);
                printf("usbhid: %s: link %s\n", a->name, on ? "up" : "down");
                a->link = on;
            }
        }
        return 1;
    }
    return 0;
}

int ether_fds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < ETHER_MAX && n < max; i++)
        if (adapters[i]) {
            p[n].fd = adapters[i]->fd;
            p[n].events = POLLIN;
            p[n].revents = 0;
            n++;
        }
    return n;
}

void ether_serve(int fd)
{
    struct adapter *a = 0;
    for (int i = 0; i < ETHER_MAX && !a; i++)
        if (adapters[i] && adapters[i]->fd == fd)
            a = adapters[i];
    if (!a)
        return;
    uint8_t frame[FRAME_MAX + 4];
    ssize_t n = read(fd, frame, sizeof frame);
    if (n < 14 || n > FRAME_MAX)
        return;
    int stalled;
    int r = usbdev_bulk(a->u, a->ep_out, frame, (int)n, 200, &stalled);
    if (r == n && a->mps_out && n % a->mps_out == 0)
        r = usbdev_bulk(a->u, a->ep_out, frame, 0, 200, &stalled) == 0 ? (int)n : -1;
    if (r != n) {
        if (stalled)
            usbdev_clear_halt(a->u, a->ep_out);
        if (a->tx_fail++ == 0)
            fprintf(stderr, "usbhid: %s: a frame out failed%s\n", a->name, stalled ? " (stalled)" : "");
    }
}
