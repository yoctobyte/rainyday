/* usb: a userland USB host for one controller from the device gate, as
   the class drivers above see it, whichever kind the controller is (xHCI:
   xhci.c; EHCI: ehci.c; OHCI: ohci.c; UHCI: uhci.c; DWC2, a Raspberry Pi's: dwc2.c): the controller, the devices on it as they come
   and go (hubs handled below), and transfers to them (control,
   interrupt-IN, bulk). */
#ifndef USB_H
#define USB_H

#include "vfiodev.h"
#include <stdint.h>

struct usbhc;
struct usbdev;

/* what the driver above is told: a device appeared (it may claim it),
   an interrupt endpoint delivered a report, a device left */
struct usb_ops {
    void (*attach)(struct usbhc *h, struct usbdev *u);
    void (*report)(struct usbhc *h, struct usbdev *u, int ep, const uint8_t *buf, int len);
    void (*detach)(struct usbhc *h, struct usbdev *u);
};

/* the controller by its PCI class (0c0330 xHCI, 0c0320 EHCI, 0c0310 OHCI, 0c0300 UHCI), or a chip's own by
   its device tree name (DWC2); 0 and *why if not */
struct usbhc *usbhc_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);
int usbhc_is_usb(struct vfiodev *d);   /* a controller usbhc_open takes */
const char *usbhc_kind(struct usbhc *h);  /* "xHCI", "EHCI", "OHCI", "UHCI", "DWC2" */
void usbhc_stop(struct usbhc *h);       /* halt it; the devices detach */
/* wait up to ms for the controller and handle what happened; <0: it died */
int usbhc_run(struct usbhc *h, int ms);
/* its interrupt's descriptor, to wait on with others (POLLIN), then
   usbhc_run(h, 0); -1: none (it is polled: come back within a few ms) */
int usbhc_fd(struct usbhc *h);
/* all its descriptors to wait on (POLLIN for fd's, as each says), up to
   max; their count */
struct pollfd;
int usbhc_fds(struct usbhc *h, struct pollfd *p, int max);

/* for attach(): the device's descriptors and requests */
const uint8_t *usbdev_device_desc(struct usbdev *u);           /* 18 bytes */
const uint8_t *usbdev_config_desc(struct usbdev *u, int *len); /* the whole configuration */
int usbdev_port(struct usbdev *u);
/* the kernel's file for the device (usbfs: its /dev/bus/usb open, which
   puts a sound card or camera under it in /sys), or -1 */
int usbdev_kernel_fd(struct usbdev *u);
int usbdev_speed(struct usbdev *u);     /* 1 full, 2 low, 3 high, 4+ super */
void usbdev_set_priv(struct usbdev *u, void *p);
void *usbdev_priv(struct usbdev *u);
/* a control request; data in or out by bit 7 of type; bytes moved or -1 */
int usbdev_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len);
int usbdev_string(struct usbdev *u, int index, char *out, int n);   /* ASCII */
/* start polling interrupt-IN endpoint ep (its descriptor); reports go to ops->report */
int usbdev_interrupt_in(struct usbdev *u, const uint8_t *ep_desc);
/* a bulk endpoint (its descriptor; the SuperSpeed companion after it, or 0) */
int usbdev_bulk_open(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion);
/* one transfer of up to 64 KiB on bulk endpoint addr (bit 7: IN), waiting
   up to ms: the bytes moved, or -1 (*stalled: the endpoint halted) */
int usbdev_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled);
/* a halted bulk endpoint going again: the controller's side and the device's */
int usbdev_clear_halt(struct usbdev *u, int addr);
/* a bulk-IN endpoint (its descriptor; the SuperSpeed companion after it,
   or 0) always read: transfers of up to len bytes kept queued, each one
   done going to ops->report as an interrupt endpoint's reports do (a
   network adapter's frames). Not for an endpoint usbdev_bulk_open took.
   0, or -1 (errno ENOSYS: not on this kind of controller yet; xHCI has it) */
int usbdev_bulk_in_stream(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion, int len);
/* an interface's alternate setting (SET_INTERFACE, the host's endpoints
   following it): a camera's bandwidth, a sound card's stream on or off.
   0, or -1 (errno ENOSYS: not on this kind of controller yet: usbfs has it) */
int usbdev_set_interface(struct usbdev *u, int ifno, int alt);
/* an isochronous IN endpoint (its descriptor) always read: nurbs
   transfers of npk packets kept queued, each packet the size the
   descriptor allows (with a high-bandwidth endpoint's extra ones), and
   each one that came with data going to ops->report on its own (a UVC
   payload, a sound card's samples). Packets in error are counted
   (usbdev_iso_errors), not reported. 0, or -1 (ENOSYS as above) */
int usbdev_iso_in_stream(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs);
/* an isochronous OUT endpoint (its descriptor) always written: nurbs
   transfers of npk packets kept queued, each filled by fill(arg, buf,
   lens, npk, pkmax) just before it goes (again): the packets' lengths
   (each at most pkmax) in lens, their bytes one after another in buf; a
   sound card's samples. 0, or -1 (ENOSYS: usbfs only so far) */
typedef void (*usb_iso_fill)(void *arg, uint8_t *buf, int *lens, int npk, int pkmax);
int usbdev_iso_out_stream(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs, usb_iso_fill fill, void *arg);
/* the iso packets in error so far on endpoint addr (any: -1) */
long usbdev_iso_errors(struct usbdev *u);
/* a stream's transfers on endpoint addr (bulk or iso) given back and
   freed, before its interface goes back to alternate setting 0 */
int usbdev_stream_stop(struct usbdev *u, int addr);

#endif
