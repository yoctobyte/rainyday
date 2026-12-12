/* rpusb: what rumpusb (drivers/rumpusb: NetBSD's USB stack as a process)
   says to its clients (ticket 0080): libusb-1.0's backend over its Unix
   socket, /run/rumpusb.sock (route A, drivers/libusb), and the kernel over
   /dev/usb-host (route B, kernel/dev/usbfs.c: Linux's usbfs, so
   /dev/bus/usb and unmodified libusb). Shared by all three.

   Every message is a header, then hdr.len bytes. A client opens two
   connections for a device: one for requests answered in turn (LIST,
   OPEN, SET_CONFIG, ...), and, after OPEN gave it a handle, one bound to
   that handle by EVENTS on which it submits transfers and their
   completions come back, in any order (libusb's event loop polls it).
   Both ends are on one machine: native byte order and layout.

   LIST      -> reply: len bytes of device records (struct rpusb_dev, then
                desclen bytes: the device descriptor, then every
                configuration descriptor whole)
   OPEN      arg0 device id -> reply: status, arg0 the handle
   CLOSE     (the request connection's handle) -> reply
   SET_CONFIG arg0 value; GET_CONFIG -> arg0; CLAIM/RELEASE arg0 interface;
   SET_ALT   arg0 interface, arg1 alternate setting; CLEAR_HALT arg0
             endpoint; RESET -> reply: status
   EVENTS    arg0 handle: this connection carries that handle's transfers
   SUBMIT    tag (the client's), arg0 type (RPUSB_T_*), arg1 endpoint,
             arg2 length, arg3 iso packets, arg4 flags; then the iso
             packets' lengths (uint32 each), then for OUT (and control:
             the 8-byte setup packet first) the data
   COMPLETE  tag, status, arg0 bytes moved; then for isochronous the
             packets' (length moved, status) pairs (uint32 each); then IN
             data (control: after its setup, not repeated)
   CANCEL    arg1 endpoint: what is queued there ends; with arg0 bit 0
             (RPUSB_CANCEL_ONE), only the transfer with this tag (the rest
             go on; one that ended already: nothing). Its COMPLETE comes
             with RPUSB_E_CANCELLED

   The kernel's link (/dev/usb-host) is one descriptor, one message a
   read() or write(), whole. rumpusb tells the kernel of each device, ADD
   (arg0 its id; then a struct rpusb_dev and its descriptors, as LIST's
   records) and REMOVE (arg0), and answers its requests: those of a client
   above, each with the device's id in arg5 (no EVENTS: the one link
   carries every device's transfers; tags are the kernel's). */
#ifndef RAINYDAY_RPUSB_H
#define RAINYDAY_RPUSB_H
#ifdef _KERNEL                          /* (NetBSD's, in rumpusb's rump kernel: no <stdint.h>) */
#include <sys/types.h>
#else
#include <stdint.h>
#endif

#define RPUSB_SOCKET "/run/rumpusb.sock"
#define RPUSB_MAGIC 0x52505542u         /* "RPUB": the first word of every header */

enum {
    RPUSB_LIST = 1, RPUSB_OPEN, RPUSB_CLOSE, RPUSB_SET_CONFIG, RPUSB_GET_CONFIG,
    RPUSB_CLAIM, RPUSB_RELEASE, RPUSB_SET_ALT, RPUSB_CLEAR_HALT, RPUSB_RESET,
    RPUSB_EVENTS, RPUSB_SUBMIT, RPUSB_COMPLETE, RPUSB_CANCEL,
    RPUSB_ADD, RPUSB_REMOVE,
};
#define RPUSB_CANCEL_ONE 1u             /* CANCEL's arg0: the tag's transfer alone */
#define RPUSB_HOST_MAX (RPUSB_URB_MAX + 65536u)   /* the kernel link: the most one message is */
#define RPUSB_URB_MAX (1u << 20)        /* the kernel link: the most one transfer moves */

/* transfer types: as USB's (and libusb's) */
#define RPUSB_T_CONTROL 0
#define RPUSB_T_ISOC 1
#define RPUSB_T_BULK 2
#define RPUSB_T_INTR 3

/* status: 0, or one of these (libusb maps them to its own) */
#define RPUSB_E_IO -1
#define RPUSB_E_INVAL -2
#define RPUSB_E_NODEV -4
#define RPUSB_E_NOTFOUND -5
#define RPUSB_E_BUSY -6
#define RPUSB_E_TIMEOUT -7
#define RPUSB_E_OVERFLOW -8
#define RPUSB_E_PIPE -9                 /* stalled */
#define RPUSB_E_NOMEM -11
#define RPUSB_E_CANCELLED -100          /* (a transfer's: cancelled) */
#define RPUSB_E_SHORT -101              /* (not an error: less than asked, allowed) */

#define RPUSB_MAX_PAYLOAD (16u << 20)   /* the most one message carries */
#define RPUSB_MAX_ISO 1024              /* packets in one isochronous transfer */

struct rpusb_hdr {
    uint32_t magic, op;
    uint32_t len;                       /* bytes after the header */
    int32_t status;
    uint64_t tag;
    uint32_t arg[6];
};

struct rpusb_dev {
    uint32_t id;                        /* for OPEN */
    uint8_t bus, addr, port, speed;     /* speed: libusb's (1 low, 2 full, 3 high, 4 super) */
    uint32_t desclen;
    uint8_t config;                     /* the active configuration's value (0: none) */
    uint8_t strlen[3];                  /* its manufacturer, product and serial strings (UTF-8,
                                           unterminated): after the descriptors, in that order */
};

#endif
