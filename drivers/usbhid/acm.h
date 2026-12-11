/* acm: USB modems and serial adapters of the Communications Device Class's
   Abstract Control Model (CDC-ACM: an ESP32-S3's USB serial port, Arduinos,
   modems) for the USB driver; each one becomes a tty, /dev/ttyACMn, served
   through the kernel's /dev/tty-host (ticket 0089). */
#ifndef ACM_H
#define ACM_H

#include "../lib/usb.h"
#include <poll.h>

#define ACM_MAX 8

/* /dev/tty-host opened while that is still allowed (root, before
   confinement): each device's tty is made through it later. -1 if not
   (no ttys then, nothing else lost) */
int acm_preopen(void);
/* a device enumerated: its ACM function claimed (1), or none (0) */
int acm_attach(struct usbdev *u);
void acm_detach(struct usbdev *u);
/* an endpoint of a device delivered: data or a notification of ours (1), or not (0) */
int acm_report(struct usbdev *u, int ep, const uint8_t *buf, int len);
/* the ttys' masters, to wait on (POLLIN): data from programs, or their settings changed */
int acm_fds(struct pollfd *p, int max);
void acm_serve(int fd);

#endif
