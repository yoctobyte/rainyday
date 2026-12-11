/* uvc: USB cameras of the USB Video Class (UVC 1.0-1.5: webcams,
   endoscopes, capture sticks) for the USB driver; each one becomes
   /dev/videoN, a V4L2 capture device served through the kernel's
   /dev/dri-host (DRIHOST_KIND_VIDEO; ticket 0089). MJPEG and the
   uncompressed YUYV and NV12, isochronous or bulk. */
#ifndef UVC_H
#define UVC_H

#include "../lib/usb.h"
#include <poll.h>

#define UVC_MAX 4

/* /dev/dri-host opened while that is still allowed (root, before
   confinement): each camera's node is made through it later (DRIHOST_NEW).
   -1 if not (no cameras then, nothing else lost) */
int uvc_preopen(void);
/* a device enumerated: its video function taken (1), or none (0) */
int uvc_attach(struct usbdev *u);
void uvc_detach(struct usbdev *u);
/* an endpoint delivered: a payload of ours (1), or not (0) */
int uvc_report(struct usbdev *u, int ep, const uint8_t *buf, int len);
/* the cameras' server files, to wait on (POLLIN: programs' requests) */
int uvc_fds(struct pollfd *p, int max);
void uvc_serve(int fd);

#endif
