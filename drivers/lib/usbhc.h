/* usbhc: what a host controller driver and usb.c share (not for the class
   drivers: they use usb.h). Each controller and each device starts with
   these, the controller's own state after them. usb.c does what is the
   same for every kind: enumeration's descriptors, hubs (USB 2.0 chapter
   11), telling the class drivers. */
#ifndef USBHC_H
#define USBHC_H

#include "usb.h"
#include <poll.h>

#define USB_ROOT_PORTS 64
#define USB_HUB_PORTS 15                /* (a hub's ports: at most 15 in an xHCI route string's nibble) */

struct usbdev_ops {
    int (*control)(struct usbdev *u, int type, int req, int value, int index, void *data, int len);
    int (*interrupt_in)(struct usbdev *u, const uint8_t *ep_desc);
    int (*bulk_open)(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion);
    int (*bulk)(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled);
    int (*clear_halt)(struct usbdev *u, int addr);
    int (*bulk_in_stream)(struct usbdev *u, const uint8_t *ep_desc, const uint8_t *companion, int len);
    /* optional (0: ENOSYS) */
    int (*set_interface)(struct usbdev *u, int ifno, int alt);
    int (*iso_in_stream)(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs);
    int (*stream_stop)(struct usbdev *u, int addr);
    long (*iso_errors)(struct usbdev *u);
    int (*iso_out_stream)(struct usbdev *u, const uint8_t *ep_desc, int npk, int nurbs, usb_iso_fill fill, void *arg);
    int (*kernel_fd)(struct usbdev *u);
};

struct usbhc_ops {
    const char *kind;
    int (*run)(struct usbhc *h, int ms);
    int (*fd)(struct usbhc *h);
    void (*stop)(struct usbhc *h);
    /* a device on port of hub (0: a root port), reset and enabled, at
       speed: made, linked (usbdev_link), addressed, enumerated
       (usbdev_enumerate); freed again if that fails */
    void (*dev_new)(struct usbhc *h, struct usbdev *hub, int port, int speed);
    /* a device gone: usbdev_unlink, then the controller's part freed */
    void (*dev_free)(struct usbhc *h, struct usbdev *u);
    /* optional: several descriptors to wait on (usbfs: one per device);
       without it, fd's one */
    int (*fds)(struct usbhc *h, struct pollfd *p, int max);
};

struct usbdev {
    const struct usbdev_ops *ops;
    struct usbhc *hc;
    int port, speed;                    /* port: on its hub, or the root hub's */
    struct usbdev *parent;              /* its hub; 0: on a root port */
    int depth;                          /* hubs above it */
    int hub_ports, hub_tt, hub_ep;      /* a hub: its ports, TT think time, status-change endpoint */
    uint32_t hub_changed;               /* ports its status endpoint reported */
    struct usbdev *child[USB_HUB_PORTS + 1];
    uint8_t dev[18];
    uint8_t *config;
    int config_len;
    void *priv;                         /* the class driver's */
};

struct usbhc {
    const struct usbhc_ops *ops;
    const struct usb_ops *cb;           /* the class drivers' */
    struct usbdev *root[USB_ROOT_PORTS + 1];
    int hub_work;                       /* a hub reported a port change */
};

struct usbhc *xhci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);
struct usbhc *ehci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);
struct usbhc *ohci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);
struct usbhc *uhci_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);
struct usbhc *dwc2_open(struct vfiodev *d, const struct usb_ops *ops, const char **why);

/* the clock waits go by, in ms. (Never the number of times something woke
   us: each report of a busy mouse on the same controller wakes a wait.) */
long long usbhc_ms(void);

/* a new device's place: on port of hub (0: a root port) */
void usbdev_link(struct usbhc *h, struct usbdev *u, struct usbdev *hub, int port, int speed);
/* once it answers at its address (its control requests working): its
   descriptors read, its configuration set, then a hub set up or the class
   drivers told; 0, or -1 */
int usbdev_enumerate(struct usbdev *u);
/* a device going: the devices on it (a hub) freed, the class drivers
   told, out of its hub or root port */
void usbdev_unlink(struct usbdev *u);
/* an interrupt-IN endpoint (its address) delivered a report */
void usbhc_report(struct usbdev *u, int ep, const uint8_t *buf, int len);
/* the hubs whose ports changed, all the way down (after handling events) */
void usbhc_hubs(struct usbhc *h);

#endif
