/* usbfs: the class drivers over the kernel's usbfs (/dev/bus/usb) instead
   of a controller of their own: for when another process drives the
   controller (rumpusb). root: 0 for /dev/bus/usb. */
#ifndef USBFS_H
#define USBFS_H
#include "usb.h"
struct usbhc *usbfs_open(const char *root, const struct usb_ops *ops, const char **why);
#endif
