/* xhci: a small xHCI host controller driver for a userland process, on a
   PCI device from vfiodev: the controller, its root hub's ports, control
   transfers and interrupt-IN endpoints. Enough for keyboards, mice and
   tablets on the root ports (no hubs yet, no bulk or isochronous). */
#ifndef XHCI_H
#define XHCI_H

#include "../lib/vfiodev.h"
#include <stdint.h>

struct xhci;
struct usbdev;

/* what the driver above is told: a device appeared on a port (it may
   claim it), an interrupt endpoint delivered a report, a device left */
struct xhci_ops {
    void (*attach)(struct xhci *x, struct usbdev *u);
    void (*report)(struct xhci *x, struct usbdev *u, int ep, const uint8_t *buf, int len);
    void (*detach)(struct xhci *x, struct usbdev *u);
};

struct xhci *xhci_open(struct vfiodev *d, const struct xhci_ops *ops, const char **why);
void xhci_stop(struct xhci *x);                 /* halt it; the devices detach */
/* wait up to ms for the controller and handle what happened; <0: it died */
int xhci_run(struct xhci *x, int ms);

/* for attach(): the device's descriptors and requests */
const uint8_t *usbdev_device_desc(struct usbdev *u);           /* 18 bytes */
const uint8_t *usbdev_config_desc(struct usbdev *u, int *len); /* the whole configuration */
int usbdev_port(struct usbdev *u);
void usbdev_set_priv(struct usbdev *u, void *p);
void *usbdev_priv(struct usbdev *u);
/* a control request; data in or out by bit 7 of type; bytes moved or -1 */
int usbdev_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len);
int usbdev_string(struct usbdev *u, int index, char *out, int n);   /* ASCII */
/* start polling interrupt-IN endpoint ep (its descriptor); reports go to ops->report */
int usbdev_interrupt_in(struct usbdev *u, const uint8_t *ep_desc);

#endif
