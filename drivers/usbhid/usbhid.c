/* usbhid: a userland driver for USB keyboards, mice and tablets on an xHCI
   controller given to the device gate (vfio-pci.ids=...). Each HID
   interface becomes an input device through /dev/uinput, named as the
   device names itself. Runs on Gibux and on Linux.

   usbhid [-v] [-w] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first xHCI controller
   (class 0c0330) in /dev/vfio that nobody else holds.
   -v: the HID fields found, and each report. -w: run under init's
   respawn: with no controller, wait for ever instead of exiting (and
   after a failure, wait 5 s before exiting).
   SIGTERM or SIGINT: stop the controller, remove the devices, exit. */
#define _GNU_SOURCE
#include "../lib/uinputdev.h"
#include "../lib/vfiodev.h"
#include "hid.h"
#include "xhci.h"
#include <dirent.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_IFACES 4

struct iface {
    int dci;                            /* its interrupt endpoint */
    struct hid hid;
    struct uinputdev *in;
};

struct dev {
    struct iface i[MAX_IFACES];
    int n;
};

static volatile sig_atomic_t stop;
static int verbose;                     /* -v: the fields found, and each report */
static void on_signal(int s) { (void)s; stop = 1; }

static void emit(void *arg, int type, int code, int value) { uinputdev_event(arg, type, code, value); }

static void attach(struct xhci *x, struct usbdev *u)
{
    (void)x;
    const uint8_t *dd = usbdev_device_desc(u);
    int len;
    const uint8_t *c = usbdev_config_desc(u, &len);
    char name[80];
    if (usbdev_string(u, dd[15], name, sizeof name) <= 0)
        snprintf(name, sizeof name, "USB HID %04x:%04x", dd[8] | dd[9] << 8, dd[10] | dd[11] << 8);
    struct dev *v = calloc(1, sizeof *v);
    if (!v)
        return;
    usbdev_set_priv(u, v);
    /* the descriptors: interface (4), HID (0x21), endpoint (5), in that order */
    const uint8_t *ifd = 0;
    int report_len = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4) {
            ifd = p[5] == 3 ? p : 0;    /* class HID */
            report_len = 0;
        } else if (p[1] == 0x21 && ifd && p[0] >= 9) {
            report_len = p[7] | p[8] << 8;
        } else if (p[1] == 5 && ifd && report_len && (p[2] & 0x80) && (p[3] & 3) == 3 && v->n < MAX_IFACES) {
            struct iface *f = &v->i[v->n];
            int num = ifd[2], boot = ifd[6] == 1;
            ifd = 0;                    /* (one interrupt-IN endpoint per interface) */
            uint8_t *rd = malloc((size_t)report_len);
            if (!rd)
                continue;
            usbdev_control(u, 0x21, 0x0A, 0, num, 0, 0);       /* SET_IDLE: only changes */
            if (boot)
                usbdev_control(u, 0x21, 0x0B, 1, num, 0, 0);   /* SET_PROTOCOL: report */
            int ok = usbdev_control(u, 0x81, 6, 0x2200, num, rd, report_len) >= 0
                     && hid_parse(&f->hid, rd, report_len) == 0;
            free(rd);
            if (!ok)
                continue;
            enum uinput_kind kind = f->hid.abs_xy ? UINPUT_TABLET : f->hid.rel_xy ? UINPUT_MOUSE : UINPUT_KEYBOARD;
            f->in = uinputdev_new(kind, name, (uint16_t)(dd[8] | dd[9] << 8), (uint16_t)(dd[10] | dd[11] << 8),
                                  f->hid.abs_max);
            if (!f->in) {
                fprintf(stderr, "usbhid: %s: no input device: %s\n", name, strerror(errno));
                continue;
            }
            f->dci = 2 * (p[2] & 15) + 1;
            if (usbdev_interrupt_in(u, p) < 0) {
                uinputdev_free(f->in);
                continue;
            }
            for (int k = 0; verbose && k < f->hid.n; k++) {
                struct hid_field *h = &f->hid.f[k];
                printf("usbhid:   field page %x usage %x-%x id %d bit %d size %d count %d %s%s\n", h->page, h->usage,
                       h->usage_max, h->id, h->bit, h->size, h->count, h->array ? "array" : "var",
                       h->relative ? " rel" : "");
            }
            printf("usbhid: port %d: %s (%s)\n", usbdev_port(u), name,
                   kind == UINPUT_TABLET ? "tablet" : kind == UINPUT_MOUSE ? "mouse" : "keyboard");
            v->n++;
        }
    }
}

static void report(struct xhci *x, struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    (void)x;
    struct dev *v = usbdev_priv(u);
    for (int i = 0; v && i < v->n; i++)
        if (v->i[i].dci == ep) {
            if (verbose) {
                printf("usbhid: port %d ep %d:", usbdev_port(u), ep);
                for (int k = 0; k < len; k++)
                    printf(" %02x", buf[k]);
                printf("\n");
            }
            hid_report(&v->i[i].hid, buf, len, emit, v->i[i].in);
            uinputdev_sync(v->i[i].in);
        }
}

static void detach(struct xhci *x, struct usbdev *u)
{
    (void)x;
    struct dev *v = usbdev_priv(u);
    if (!v)
        return;
    for (int i = 0; i < v->n; i++)
        uinputdev_free(v->i[i].in);
    if (v->n)
        printf("usbhid: port %d: gone\n", usbdev_port(u));
    free(v);
    usbdev_set_priv(u, 0);
}

/* the first xHCI controller in /dev/vfio that we can have */
static struct vfiodev *find_xhci(const char **why)
{
    DIR *dir = opendir("/dev/vfio");
    struct dirent *e;
    struct vfiodev *d = 0;
    *why = "no xHCI controller in /dev/vfio";
    while (dir && !d && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "vfio"))
            continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/vfio/%s", e->d_name);
        const char *w;
        if (!(d = vfiodev_open(path, 0, &w)))
            continue;
        if (vfiodev_cfg_read32(d, 8) >> 8 != 0x0C0330) {
            vfiodev_close(d);
            d = 0;
        }
    }
    if (dir)
        closedir(dir);
    errno = d ? 0 : ENODEV;
    return d;
}

static int wait_mode;

static int fail(void)
{
    if (wait_mode)
        sleep(5);                       /* (init respawns us: not too fast) */
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    const char *why = "";
    for (; argc > 1 && argv[1][0] == '-'; argc--, argv++)
        if (!strcmp(argv[1], "-v"))
            verbose = 1;
        else if (!strcmp(argv[1], "-w"))
            wait_mode = 1;
    struct vfiodev *d = argc > 1 ? vfiodev_open(argv[1], 0, &why) : find_xhci(&why);
    if (!d) {
        if (wait_mode && errno == ENODEV)
            for (;;)
                pause();                /* nothing to drive on this machine */
        fprintf(stderr, "usbhid: no device: %s: %s\n", why, strerror(errno));
        return fail();
    }
    static const struct xhci_ops ops = { attach, report, detach };
    struct xhci *x = xhci_open(d, &ops, &why);
    if (!x) {
        fprintf(stderr, "usbhid: %s: the controller: %s\n", vfiodev_name(d), why);
        return fail();
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    printf("usbhid: %s: running (%s)\n", vfiodev_name(d), vfiodev_iommu(d) ? "IOMMU" : "no IOMMU");
    int r = 0;
    while (!stop)
        if (xhci_run(x, 100) < 0) {
            r = 1;
            break;
        }
    xhci_stop(x);
    vfiodev_close(d);
    return r ? fail() : 0;
}
