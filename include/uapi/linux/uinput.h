/* Rainyday uapi: <linux/uinput.h>, input devices made from user space
   (kernel/dev/uinput.c): set up, given capabilities, created, then fed
   struct input_event by write(). Numbers and layouts are Linux's (facts of
   its ABI, see PROVENANCE.md); the words are ours. Only what Rainyday
   implements is defined; the rest is named in comments, so needing it fails
   at compile time. struct input_id, input_absinfo and the event codes come
   from <linux/input.h> (the C library's). */
#ifndef RAINYDAY_UAPI_LINUX_UINPUT_H
#define RAINYDAY_UAPI_LINUX_UINPUT_H

#include <linux/types.h>
#include <linux/input.h>
#include <sys/ioctl.h>                  /* _IO, _IOW, _IOR, _IOC */

#define UINPUT_VERSION       5
#define UINPUT_MAX_NAME_SIZE 80

#define UINPUT_IOCTL_BASE 'U'

/* the device's identity and name, before UI_DEV_CREATE */
struct uinput_setup {
    struct input_id id;
    char name[UINPUT_MAX_NAME_SIZE];
    __u32 ff_effects_max;               /* (no force feedback in Rainyday: 0) */
};

/* one absolute axis's range, before UI_DEV_CREATE */
struct uinput_abs_setup {
    __u16 code;                         /* ABS_X, ... */
    struct input_absinfo absinfo;
};

#define UI_DEV_CREATE  _IO(UINPUT_IOCTL_BASE, 1)
#define UI_DEV_DESTROY _IO(UINPUT_IOCTL_BASE, 2)
#define UI_DEV_SETUP   _IOW(UINPUT_IOCTL_BASE, 3, struct uinput_setup)
#define UI_ABS_SETUP   _IOW(UINPUT_IOCTL_BASE, 4, struct uinput_abs_setup)

/* capabilities, before UI_DEV_CREATE (arg: the type or code) */
#define UI_SET_EVBIT   _IOW(UINPUT_IOCTL_BASE, 100, int)
#define UI_SET_KEYBIT  _IOW(UINPUT_IOCTL_BASE, 101, int)
#define UI_SET_RELBIT  _IOW(UINPUT_IOCTL_BASE, 102, int)
#define UI_SET_ABSBIT  _IOW(UINPUT_IOCTL_BASE, 103, int)
#define UI_SET_MSCBIT  _IOW(UINPUT_IOCTL_BASE, 104, int)
#define UI_SET_LEDBIT  _IOW(UINPUT_IOCTL_BASE, 105, int)
#define UI_SET_SNDBIT  _IOW(UINPUT_IOCTL_BASE, 106, int)      /* (accepted; not reported yet) */
#define UI_SET_PHYS    _IOW(UINPUT_IOCTL_BASE, 108, char *)   /* (accepted; not kept yet) */
#define UI_SET_SWBIT   _IOW(UINPUT_IOCTL_BASE, 109, int)      /* (accepted; not reported yet) */
#define UI_SET_PROPBIT _IOW(UINPUT_IOCTL_BASE, 110, int)      /* (accepted; not reported yet) */

/* after UI_DEV_CREATE */
#define UI_GET_SYSNAME(len) _IOC(_IOC_READ, UINPUT_IOCTL_BASE, 44, len)  /* "inputN" */
#define UI_GET_VERSION      _IOR(UINPUT_IOCTL_BASE, 45, unsigned int)

/* not in Rainyday: force feedback -- UI_SET_FFBIT (107), UI_BEGIN_FF_UPLOAD,
   UI_END_FF_UPLOAD, UI_BEGIN_FF_ERASE, UI_END_FF_ERASE (200-203), struct
   uinput_ff_upload and uinput_ff_erase, EV_UINPUT, UI_FF_UPLOAD, UI_FF_ERASE */

/* the older setup: one write() of this before UI_DEV_CREATE, instead of
   UI_DEV_SETUP and UI_ABS_SETUP */
struct uinput_user_dev {
    char name[UINPUT_MAX_NAME_SIZE];
    struct input_id id;
    __u32 ff_effects_max;
    __s32 absmax[ABS_CNT];
    __s32 absmin[ABS_CNT];
    __s32 absfuzz[ABS_CNT];
    __s32 absflat[ABS_CNT];
};

#endif
