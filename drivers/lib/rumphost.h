/* rumphost (rumphost.c): the host side of a rump kernel over one gated PCI device */
#ifndef RUMPHOST_H
#define RUMPHOST_H
struct vfiodev;
extern struct vfiodev *rumphost_gate;   /* the device (set before rump_init) */
extern const char *rumphost_who;        /* the program, for messages */
#endif
