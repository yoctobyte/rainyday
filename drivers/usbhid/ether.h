/* ether: USB network adapters of the Communications Device Class's
   Ethernet Control Model (CDC-ECM) for the USB driver; each one becomes
   an Ethernet interface (a TAP, made by nbdkeeper), named eth%d. */
#ifndef ETHER_H
#define ETHER_H

#include "../lib/usb.h"
#include <poll.h>

#define ETHER_MAX 4

/* a device enumerated: its ECM function claimed (1), or none (0) */
int ether_attach(struct usbdev *u);
void ether_detach(struct usbdev *u);
/* an endpoint of a device delivered: a frame or a notification of ours (1), or not (0) */
int ether_report(struct usbdev *u, int ep, const uint8_t *buf, int len);
/* the interfaces' descriptors, to wait on (POLLIN): frames to send; how many */
int ether_fds(struct pollfd *p, int max);
/* one of those is readable: send what the system queued */
void ether_serve(int fd);

#endif
