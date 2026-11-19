/* Rainyday: /dev/uinput (major 10, minor 223), Linux's way for a process to
   make an input device: it says what the device can send (UI_SET_*BIT),
   names it (UI_DEV_SETUP, or the older write of struct uinput_user_dev),
   creates it (UI_DEV_CREATE: /dev/input/eventN appears), and then writes
   struct input_event, which readers of eventN get. How userland drivers
   hand keys and pointer motion back to the system. Force feedback is not
   offered. */
#include <stdint.h>
#include "input.h"
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../uaccess.h"

struct uinput {
    struct input_dev *dev;
    int named, created;
};

struct input_id_k {
    uint16_t bustype, vendor, product, version;
};

struct uinput_setup {
    struct input_id_k id;
    char name[80];
    uint32_t ff_effects_max;
};

struct uinput_abs_setup {
    uint16_t code;
    struct input_absinfo absinfo;
};

struct uinput_user_dev {                /* the older setup, by write() */
    char name[80];
    struct input_id_k id;
    uint32_t ff_effects_max;
    int32_t absmax[64], absmin[64], absfuzz[64], absflat[64];
};

struct input_event_u {
    int64_t sec, usec;
    uint16_t type, code;
    int32_t value;
};

int uinput_open(struct file **out, int flags)
{
    struct uinput *u = kzalloc(sizeof *u);
    if (!u)
        return -ENOMEM;
    u->dev = input_new("", BUS_VIRTUAL, 0, 0);
    struct file *f = u->dev ? file_new(FILE_UINPUT, flags) : 0;
    if (!f) {
        kfree(u->dev);
        kfree(u);
        return -ENOMEM;
    }
    f->priv = u;
    *out = f;
    return 0;
}

void uinput_close(struct file *f)
{
    struct uinput *u = f->priv;
    if (u->created)
        input_unregister(u->dev);       /* (it frees the device once unread) */
    else
        kfree(u->dev);
    kfree(u);
}

long uinput_read(struct file *f, void *buf, uint64_t n)
{
    (void)buf;
    (void)n;
    if (f->flags & O_NONBLOCK)
        return -EAGAIN;
    for (;;)                            /* (no force feedback requests ever come) */
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
}

int uinput_poll(struct file *f)
{
    (void)f;
    return POLLOUT;
}

long uinput_write(struct file *f, const void *buf, uint64_t n)
{
    struct uinput *u = f->priv;
    if (!u->created) {                  /* the older setup */
        if (n != sizeof(struct uinput_user_dev))
            return -EINVAL;
        const struct uinput_user_dev *s = buf;
        char name[80];
        memcpy(name, s->name, 79);
        name[79] = 0;
        input_set_name(u->dev, name, s->id.bustype, s->id.vendor, s->id.product, s->id.version);
        for (int i = 0; i < 64; i++) {
            struct input_absinfo a = { 0, s->absmin[i], s->absmax[i], s->absfuzz[i], s->absflat[i], 0 };
            input_set_abs(u->dev, i, &a);
        }
        u->named = name[0] != 0;
        return (long)n;
    }
    if (n < sizeof(struct input_event_u))
        return -EINVAL;
    uint64_t done = 0;
    for (; n - done >= sizeof(struct input_event_u); done += sizeof(struct input_event_u)) {
        struct input_event_u e;
        memcpy(&e, (const char *)buf + done, sizeof e);
        input_event(u->dev, e.type, e.code, e.value);
    }
    return (long)done;
}

#define IOC_DIR(r)  ((uint32_t)(r) >> 30)
#define IOC_SIZE(r) (((uint32_t)(r) >> 16) & 0x3FFF)
#define IOC_NR(r)   ((uint32_t)(r) & 0xFF)

long uinput_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct uinput *u = f->priv;
    if (((req >> 8) & 0xFF) != 'U')
        return -ENOTTY;
    uint32_t nr = IOC_NR(req), size = IOC_SIZE(req);
    switch (nr) {
    case 45: {                          /* UI_GET_VERSION */
        uint32_t v = 5;
        return put_user(v, arg);
    }
    case 44: {                          /* UI_GET_SYSNAME(len): "inputN" */
        if (!u->created)
            return -ENOENT;
        char s[16] = "input";
        int num = input_number(u->dev), i = 5;
        if (num >= 10)
            s[i++] = (char)('0' + num / 10);
        s[i++] = (char)('0' + num % 10);
        s[i++] = 0;
        uint32_t n = (uint32_t)i < size ? (uint32_t)i : size;
        if (copy_to_user(arg, s, n))
            return -EFAULT;
        return n;
    }
    case 1:                             /* UI_DEV_CREATE */
        if (u->created || !u->named)
            return -EINVAL;
        if (input_register(u->dev) < 0)
            return -ENOSPC;
        u->created = 1;
        return 0;
    case 2: {                           /* UI_DEV_DESTROY */
        if (!u->created)
            return -EINVAL;
        /* the next one made first (it may set up another): out of memory,
           the device stays, and u->dev is never 0 */
        struct input_dev *next = input_new("", BUS_VIRTUAL, 0, 0);
        if (!next)
            return -ENOMEM;
        input_unregister(u->dev);
        u->dev = next;
        u->created = 0;
        u->named = 0;
        return 0;
    }
    case 3: {                           /* UI_DEV_SETUP */
        if (u->created)
            return -EINVAL;
        struct uinput_setup us, *s = &us;
        if (copy_from_user(s, arg, sizeof *s))
            return -EFAULT;
        if (u->created)                 /* (again: the copy may have slept) */
            return -EINVAL;
        char name[80];
        memcpy(name, s->name, 79);
        name[79] = 0;
        input_set_name(u->dev, name, s->id.bustype, s->id.vendor, s->id.product, s->id.version);
        u->named = name[0] != 0;
        return 0;
    }
    case 4: {                           /* UI_ABS_SETUP */
        if (u->created)
            return -EINVAL;
        struct uinput_abs_setup as, *s = &as;
        if (copy_from_user(s, arg, sizeof *s))
            return -EFAULT;
        if (u->created)
            return -EINVAL;
        if (s->code >= 64)
            return -EINVAL;
        input_set_abs(u->dev, s->code, &s->absinfo);
        return 0;
    }
    }
    if (nr >= 100 && nr <= 110 && nr != 108) { /* UI_SET_EVBIT .. UI_SET_PROPBIT */
        if (u->created)
            return -EINVAL;
        static const int type[] = { 0, EV_KEY, EV_REL, EV_ABS, EV_MSC, EV_LED, -1, -1, -1, -1, -1 };
        int t = type[nr - 100];
        if (t < 0)
            return 0;                   /* sounds, force feedback, switches, properties: not kept */
        input_set(u->dev, t, (int)arg);     /* (type 0: the event types themselves) */
        return 0;
    }
    if (nr == 108)                      /* UI_SET_PHYS: (not kept) */
        return 0;
    return -EINVAL;
}
