/* uinputdev: input devices a userland driver makes through /dev/uinput
   (Rainyday or Linux), so its keys and pointer motion reach /dev/input like
   any keyboard's or mouse's. Linux key and button codes
   (<linux/input-event-codes.h>). */
#ifndef UINPUTDEV_H
#define UINPUTDEV_H

#include <stdint.h>

enum uinput_kind {
    UINPUT_KEYBOARD,                    /* every key */
    UINPUT_MOUSE,                       /* buttons, relative X/Y, wheel */
    UINPUT_TABLET,                      /* buttons, absolute X/Y in 0..max, wheel */
};

struct uinputdev;

/* a device; 0 and errno on failure. max: a tablet's largest X and Y. */
struct uinputdev *uinputdev_new(enum uinput_kind kind, const char *name, uint16_t vendor,
                                uint16_t product, int max);
void uinputdev_free(struct uinputdev *u);
/* n handles on /dev/uinput opened now, for devices made later, after the
   driver has given up the right to open it; -1 if none could be */
int uinputdev_preopen(int n);
int uinputdev_key(struct uinputdev *u, int code, int down);        /* keys and buttons */
int uinputdev_rel(struct uinputdev *u, int dx, int dy, int wheel);
int uinputdev_abs(struct uinputdev *u, int x, int y);
int uinputdev_sync(struct uinputdev *u);                           /* the end of a report */
int uinputdev_event(struct uinputdev *u, int type, int code, int value);   /* any one event */

#endif
