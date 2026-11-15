/* xhci: a small xHCI host controller driver for a userland process, on a
   PCI device from vfiodev: the controller, its root hub's ports, control
   transfers, interrupt-IN endpoints, bulk endpoints (one transfer at a
   time, waited for), hubs (up to five deep). Enough for keyboards, mice,
   tablets and USB storage (no isochronous). */
#ifndef XHCI_H
#define XHCI_H

#include "vfiodev.h"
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
/* its interrupt's descriptor, to wait on with others (POLLIN), then
   xhci_run(x, 0); -1: none (it is polled: come back within a few ms) */
int xhci_fd(struct xhci *x);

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
int usbdev_speed(struct usbdev *u);     /* 1 full, 2 low, 3 high, 4+ super */

/* a bulk endpoint (its descriptor; the SuperSpeed companion after it, or 0) */
int usbdev_bulk_open(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion);
/* one transfer of up to 64 KiB on bulk endpoint addr (bit 7: IN), waiting
   up to ms: the bytes moved, or -1 (*stalled: the endpoint halted) */
int usbdev_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled);
/* a halted bulk endpoint going again: the controller's side and the device's */
int usbdev_clear_halt(struct usbdev *u, int addr);

#endif
