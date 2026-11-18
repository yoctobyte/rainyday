/* uinputdev: see uinputdev.h. */
#define _GNU_SOURCE
#include "uinputdev.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct uinputdev {
    int fd;
};

#define POOL 16
static int pool[POOL], npool;           /* handles opened ahead (uinputdev_preopen) */
static int pooled;                      /* whether handles go back to the pool */

int uinputdev_preopen(int n)
{
    pooled = 1;
    while (npool < n && npool < POOL) {
        int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            return npool ? 0 : -1;
        pool[npool++] = fd;
    }
    return 0;
}

static int get_fd(void)
{
    if (npool)
        return pool[--npool];
    return open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
}

static void put_fd(int fd)
{
    if (pooled && npool < POOL)
        pool[npool++] = fd;             /* (after UI_DEV_DESTROY a handle can make another device) */
    else
        close(fd);
}

static int emit(struct uinputdev *u, int type, int code, int value)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (uint16_t)type;
    e.code = (uint16_t)code;
    e.value = value;
    return write(u->fd, &e, sizeof e) == sizeof e ? 0 : -1;
}

struct uinputdev *uinputdev_new(enum uinput_kind kind, const char *name, uint16_t vendor,
                                uint16_t product, int max)
{
    struct uinputdev *u = calloc(1, sizeof *u);
    if (!u)
        return 0;
    if ((u->fd = get_fd()) < 0) {
        free(u);
        return 0;
    }
    int fd = u->fd, ok = 1;
    ok &= ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0;
    if (kind == UINPUT_KEYBOARD) {
        for (int k = 1; k < 249; k++)   /* KEY_ESC .. KEY_MICMUTE */
            ok &= ioctl(fd, UI_SET_KEYBIT, k) == 0;
        ok &= ioctl(fd, UI_SET_EVBIT, EV_REP) == 0;
    } else {
        for (int b = BTN_LEFT; b <= BTN_TASK; b++)
            ok &= ioctl(fd, UI_SET_KEYBIT, b) == 0;
        ok &= ioctl(fd, UI_SET_EVBIT, EV_REL) == 0 && ioctl(fd, UI_SET_RELBIT, REL_WHEEL) == 0;
        if (kind == UINPUT_MOUSE) {
            ok &= ioctl(fd, UI_SET_RELBIT, REL_X) == 0 && ioctl(fd, UI_SET_RELBIT, REL_Y) == 0;
        } else {
            ok &= ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0;
            for (int a = ABS_X; a <= ABS_Y; a++) {
                struct uinput_abs_setup s;
                memset(&s, 0, sizeof s);
                s.code = (uint16_t)a;
                s.absinfo.maximum = max;
                ok &= ioctl(fd, UI_SET_ABSBIT, a) == 0 && ioctl(fd, UI_ABS_SETUP, &s) == 0;
            }
            ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);   /* (Rainyday keeps no properties yet) */
        }
    }
    struct uinput_setup setup;
    memset(&setup, 0, sizeof setup);
    setup.id.bustype = BUS_USB;
    setup.id.vendor = vendor;
    setup.id.product = product;
    snprintf(setup.name, sizeof setup.name, "%s", name);
    if (!ok || ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        int e = errno ? errno : EINVAL;
        ioctl(fd, UI_DEV_DESTROY);
        put_fd(fd);
        free(u);
        errno = e;
        return 0;
    }
    return u;
}

void uinputdev_free(struct uinputdev *u)
{
    if (!u)
        return;
    ioctl(u->fd, UI_DEV_DESTROY);
    put_fd(u->fd);
    free(u);
}

int uinputdev_key(struct uinputdev *u, int code, int down) { return emit(u, EV_KEY, code, down ? 1 : 0); }

int uinputdev_rel(struct uinputdev *u, int dx, int dy, int wheel)
{
    int r = 0;
    if (dx)
        r |= emit(u, EV_REL, REL_X, dx);
    if (dy)
        r |= emit(u, EV_REL, REL_Y, dy);
    if (wheel)
        r |= emit(u, EV_REL, REL_WHEEL, wheel);
    return r;
}

int uinputdev_abs(struct uinputdev *u, int x, int y)
{
    return emit(u, EV_ABS, ABS_X, x) | emit(u, EV_ABS, ABS_Y, y);
}

int uinputdev_sync(struct uinputdev *u) { return emit(u, EV_SYN, SYN_REPORT, 0); }

int uinputdev_event(struct uinputdev *u, int type, int code, int value) { return emit(u, type, code, value); }
