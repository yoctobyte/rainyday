/* storage: USB mass storage (class 8: the SCSI transparent command set
   over Bulk-Only Transport) for the USB driver; each disk becomes a block
   device, /dev/nbdN, through nbdkeeper. */
#ifndef STORAGE_H
#define STORAGE_H

#include "../lib/xhci.h"
#include <poll.h>

#define STORAGE_MAX 8

/* a device enumerated: its storage interface claimed (1), or none (0) */
int storage_attach(struct usbdev *u);
void storage_detach(struct usbdev *u);
/* the disks' sockets, to wait on (POLLIN); how many */
int storage_fds(struct pollfd *p, int max);
/* one of those is readable: answer what the kernel asks */
void storage_serve(int fd);
/* now and then (each pass of the loop): media that came, went or changed */
void storage_tick(void);

#endif
