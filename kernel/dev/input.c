/* Rainyday: input devices and evdev (/dev/input/eventN, major 13, minors
   64 up), as Linux offers them: each reader has its own queue of
   struct input_event; the EVIOC* ioctls describe the device; a grab
   (EVIOCGRAB) gives one reader all the events. Linux is the reference
   (include/uapi/linux/input.h, drivers/input/evdev.c). */
#include <stdint.h>
#include "input.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "asm/clock.h"

#define NDEV 32                         /* event0 .. event31 */
#define QLEN 128                        /* events a reader may fall behind */
#define KEY_CNT 0x300

struct input_event_k {                  /* Linux's struct input_event, 64-bit */
    int64_t sec, usec;
    uint16_t type, code;
    int32_t value;
};

struct input_id {
    uint16_t bustype, vendor, product, version;
};

struct evclient;

struct input_dev {
    char name[80];
    struct input_id id;
    uint64_t evbit[1], keybit[KEY_CNT / 64], relbit[1], absbit[1], mscbit[1], ledbit[1], repbit[1], propbit[1];
    uint64_t key[KEY_CNT / 64];         /* the keys down now */
    uint64_t led[1];
    struct input_absinfo abs[64];
    int num;                            /* eventN; -1 until registered */
    int live;
    int pending;                        /* events since the last SYN_REPORT */
    int readers;
    struct evclient *clients, *grab;
};

struct evclient {
    struct input_dev *dev;
    struct evclient *next;
    struct input_event_k q[QLEN];
    unsigned head, tail;                /* tail: next to read */
    int clock;                          /* CLOCK_REALTIME (0), MONOTONIC (1), BOOTTIME (7) */
    int revoked;
};

static struct input_dev *devs[NDEV];
static int nodes_ready;

static int test(const uint64_t *b, int bit) { return (b[bit / 64] >> (bit % 64)) & 1; }
static void set(uint64_t *b, int bit, int on)
{
    if (on)
        b[bit / 64] |= 1ULL << (bit % 64);
    else
        b[bit / 64] &= ~(1ULL << (bit % 64));
}

/* a type's bitmap and its size in bits, as Linux has them */
static uint64_t *bits(struct input_dev *d, int type, int *max)
{
    switch (type) {
    case 0:      *max = 0x20;    return d->evbit;
    case EV_KEY: *max = KEY_CNT; return d->keybit;
    case EV_REL: *max = 0x10;    return d->relbit;
    case EV_ABS: *max = 0x40;    return d->absbit;
    case EV_MSC: *max = 0x08;    return d->mscbit;
    case EV_LED: *max = 0x10;    return d->ledbit;
    case EV_REP: *max = 0x02;    return d->repbit;
    }
    *max = 0;
    return 0;
}

struct input_dev *input_new(const char *name, uint16_t bus, uint16_t vendor, uint16_t product)
{
    struct input_dev *d = kzalloc(sizeof *d);
    if (!d)
        return 0;
    d->num = -1;
    input_set_name(d, name, bus, vendor, product, 1);
    set(d->evbit, EV_SYN, 1);
    return d;
}

void input_set_name(struct input_dev *d, const char *name, uint16_t bus, uint16_t vendor,
                    uint16_t product, uint16_t version)
{
    size_t n = strlen(name);
    if (n > sizeof d->name - 1)
        n = sizeof d->name - 1;
    memcpy(d->name, name, n);
    d->name[n] = 0;
    d->id = (struct input_id){ bus, vendor, product, version };
}

void input_set(struct input_dev *d, int type, int code)
{
    int max;
    uint64_t *b = d ? bits(d, type, &max) : 0;
    if (!b || code < 0 || code >= max)
        return;
    set(d->evbit, type, 1);
    set(b, code, 1);
}

int input_has(struct input_dev *d, int type, int code)
{
    int max;
    uint64_t *b = bits(d, type, &max);
    if (type == EV_SYN)
        return 1;
    return b && code >= 0 && code < max && test(d->evbit, type) && test(b, code);
}

void input_set_abs(struct input_dev *d, int code, const struct input_absinfo *a)
{
    if (code >= 0 && code < 64)
        d->abs[code] = *a;
}

int input_number(struct input_dev *d)
{
    return d->num;
}

static void node_name(char *s, int num)         /* "input/eventN" */
{
    memcpy(s, "input/event", 11);
    int i = 11;
    if (num >= 10)
        s[i++] = (char)('0' + num / 10);
    s[i++] = (char)('0' + num % 10);
    s[i] = 0;
}

static void make_node(struct input_dev *d)
{
    char name[16];
    node_name(name, d->num);
    cred_kernel(1);                     /* (a driver process's uinput: the kernel's node, not its) */
    fs_mknod(fs_ipath(mount_devroot()), name, S_IFCHR | 0660, DEV(13, 64 + d->num));
    cred_kernel(0);
}

void input_make_nodes(void)
{
    struct inode *ip;
    fs_create(fs_ipath(mount_devroot()), "input", S_IFDIR | 0755, &ip);
    fs_mknod(fs_ipath(mount_devroot()), "uinput", S_IFCHR | 0600, DEV_UINPUT);
    nodes_ready = 1;
    for (int i = 0; i < NDEV; i++)
        if (devs[i])
            make_node(devs[i]);
}

int input_register(struct input_dev *d)
{
    if (!d)
        return -EINVAL;
    for (int i = 0; i < NDEV; i++)
        if (!devs[i]) {
            devs[i] = d;
            d->num = i;
            d->live = 1;
            if (nodes_ready)
                make_node(d);
            return 0;
        }
    return -ENOSPC;
}

void input_unregister(struct input_dev *d)
{
    if (!d || !d->live)
        return;
    char name[16];
    node_name(name, d->num);
    if (nodes_ready) {
        cred_kernel(1);
        fs_unlink(fs_ipath(mount_devroot()), name);
        cred_kernel(0);
    }
    devs[d->num] = 0;
    d->live = 0;
    wakeup(&poll_chan);                 /* readers see it gone */
    if (!d->readers)
        kfree(d);
}

static void push(struct evclient *c, struct input_event_k *e)
{
    if (c->head - c->tail >= QLEN) {    /* full: what was queued is lost, and it says so */
        c->tail = c->head;
        struct input_event_k drop = *e;
        drop.type = EV_SYN;
        drop.code = SYN_DROPPED;
        drop.value = 0;
        c->q[c->head++ % QLEN] = drop;
    }
    c->q[c->head++ % QLEN] = *e;
}

/* a reader that has just read a state (EVIOCGKEY, LED, SND, SW) drops its
   queued events of that type, and the reports left empty by that, but
   not a report at the head of the queue (Linux's __evdev_flush_queue) */
static void flush_type(struct evclient *c, int type)
{
    unsigned head = c->tail;
    int num = 1;
    for (unsigned i = c->tail; i != c->head; i++) {
        struct input_event_k *e = &c->q[i % QLEN];
        int report = e->type == EV_SYN && e->code == SYN_REPORT;
        if (e->type == type || (report && !num))
            continue;
        if (head != i)
            c->q[head % QLEN] = *e;
        head++;
        num = report ? 0 : num + 1;
    }
    c->head = head;
}

void input_event(struct input_dev *d, int type, int code, int value)
{
    if (!d || !d->live || !input_has(d, type, code))
        return;
    if (type == EV_KEY) {
        int down = test(d->key, code);
        if (value == 1 && down)
            value = 2;                  /* (held: the keyboard repeats it) */
        else if (value == 0 && !down)
            return;
        else if (value == 2 && !down)
            value = 1;
        set(d->key, code, value != 0);
    } else if (type == EV_LED) {
        if (test(d->led, code) == (value != 0))
            return;
        set(d->led, code, value != 0);
    } else if (type == EV_ABS && code < 64) {
        if (d->abs[code].value == value)
            return;
        d->abs[code].value = value;
    } else if (type == EV_REL && value == 0) {
        return;
    } else if (type == EV_SYN && code == SYN_REPORT) {
        if (!d->pending)
            return;                     /* an empty packet: nothing to report */
        d->pending = 0;
    }
    if (type != EV_SYN)
        d->pending++;
    int64_t rs, rns;
    realtime_now(&rs, &rns);
    uint64_t mono = clock_ns();
    for (struct evclient *c = d->clients; c; c = c->next) {
        if ((d->grab && d->grab != c) || c->revoked)
            continue;
        struct input_event_k e = { 0, 0, (uint16_t)type, (uint16_t)code, value };
        if (c->clock == 0) {
            e.sec = rs;
            e.usec = rns / 1000;
        } else {
            e.sec = (int64_t)(mono / 1000000000);
            e.usec = (int64_t)(mono % 1000000000 / 1000);
        }
        push(c, &e);
    }
    if (type == EV_SYN)
        wakeup(&poll_chan);
}

/* ---- the files ---- */

int evdev_open(uint32_t rdev, struct file **out, int flags)
{
    int minor = (int)(rdev & 0xFF) - 64;
    if (minor < 0 || minor >= NDEV || !devs[minor])
        return -ENODEV;
    struct input_dev *d = devs[minor];
    struct evclient *c = kzalloc(sizeof *c);
    if (!c)
        return -ENOMEM;
    struct file *f = file_new(FILE_EVDEV, flags);
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    c->dev = d;
    c->next = d->clients;
    d->clients = c;
    d->readers++;
    f->priv = c;
    *out = f;
    return 0;
}

void evdev_close(struct file *f)
{
    struct evclient *c = f->priv, **pp;
    struct input_dev *d = c->dev;
    for (pp = &d->clients; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    if (d->grab == c)
        d->grab = 0;
    kfree(c);
    if (--d->readers == 0 && !d->live)
        kfree(d);
}

static int gone(struct evclient *c)
{
    return !c->dev->live || c->revoked;
}

int evdev_poll(struct file *f)
{
    struct evclient *c = f->priv;
    if (gone(c))
        return POLLHUP | POLLERR;
    return POLLOUT | (c->head != c->tail ? POLLIN : 0);
}

long evdev_read(struct file *f, void *buf, uint64_t n)
{
    struct evclient *c = f->priv;
    if (n < sizeof(struct input_event_k))
        return -EINVAL;
    while (c->head == c->tail) {
        if (gone(c))
            return -ENODEV;
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
    }
    if (gone(c))
        return -ENODEV;
    uint64_t done = 0;
    while (c->head != c->tail && n - done >= sizeof(struct input_event_k)) {
        memcpy((char *)buf + done, &c->q[c->tail++ % QLEN], sizeof(struct input_event_k));
        done += sizeof(struct input_event_k);
    }
    return (long)done;
}

/* events written to a device: as if it sent them (an LED, mostly) */
long evdev_write(struct file *f, const void *buf, uint64_t n)
{
    struct evclient *c = f->priv;
    if (gone(c))
        return -ENODEV;
    if (n < sizeof(struct input_event_k))
        return -EINVAL;
    uint64_t done = 0;
    for (; n - done >= sizeof(struct input_event_k); done += sizeof(struct input_event_k)) {
        struct input_event_k e;
        memcpy(&e, (const char *)buf + done, sizeof e);
        input_event(c->dev, e.type, e.code, e.value);
    }
    return (long)done;
}

#define IOC_DIR(r)  ((uint32_t)(r) >> 30)
#define IOC_SIZE(r) (((uint32_t)(r) >> 16) & 0x3FFF)
#define IOC_TYPE(r) (((uint32_t)(r) >> 8) & 0xFF)
#define IOC_NR(r)   ((uint32_t)(r) & 0xFF)
#define IOC_READ  2
#define IOC_WRITE 1

static long out(unsigned long arg, const void *src, uint32_t have, uint32_t room)
{
    uint32_t n = have < room ? have : room;
    if (!uvm_range_ok(current, arg, n))
        return -EFAULT;
    memcpy((void *)arg, src, n);
    return n;
}

static long out_str(unsigned long arg, const char *s, uint32_t room)
{
    if (!s)
        return -ENOENT;
    return out(arg, s, (uint32_t)strlen(s) + 1, room);
}

static int in_int(unsigned long arg, int *v)
{
    if (!uvm_range_ok(current, arg, 4))
        return -EFAULT;
    *v = *(int *)arg;
    return 0;
}

long evdev_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct evclient *c = f->priv;
    struct input_dev *d = c->dev;
    if (gone(c))
        return -ENODEV;
    uint32_t dir = IOC_DIR(req), size = IOC_SIZE(req), nr = IOC_NR(req);
    if (IOC_TYPE(req) != 'E')
        return -ENOTTY;
    int v;
    if (dir == IOC_READ) {
        switch (nr) {
        case 0x01: { int ver = 0x010001; return out(arg, &ver, 4, size) < 0 ? -EFAULT : 0; }
        case 0x02: return out(arg, &d->id, sizeof d->id, size) < 0 ? -EFAULT : 0;
        case 0x03: { unsigned rep[2] = { 250, 33 }; return out(arg, rep, 8, size) < 0 ? -EFAULT : 0; }
        case 0x06: return out_str(arg, d->name, size);
        case 0x07: return out_str(arg, d->id.bustype == BUS_I8042 ?
                                  (d->num ? "isa0060/serio1/input0" : "isa0060/serio0/input0") : 0, size);
        case 0x08: return out_str(arg, 0, size);
        case 0x09: return out(arg, d->propbit, 8, size);
        case 0x18: flush_type(c, EV_KEY); return out(arg, d->key, sizeof d->key, size);
        case 0x19: flush_type(c, EV_LED); return out(arg, d->led, 8, size);
        case 0x1a: case 0x1b: {
            flush_type(c, nr == 0x1a ? EV_SND : EV_SW);
            uint64_t z = 0;
            return out(arg, &z, 8, size);
        }
        case 0x84: { int ff = 0; return out(arg, &ff, 4, size) < 0 ? -EFAULT : 0; }
        }
        if (nr >= 0x20 && nr < 0x40) {          /* EVIOCGBIT(type, len) */
            int max;
            uint64_t *b = bits(d, (int)nr - 0x20, &max);
            uint64_t zero[2] = { 0, 0 };
            if (!b) {                           /* a type it has none of */
                static const uint8_t len[0x20] = { [0x12] = 8, [0x15] = 16, [0x05] = 8 };
                return out(arg, zero, len[nr - 0x20] ? len[nr - 0x20] : 8, size);
            }
            return out(arg, b, (uint32_t)(max + 63) / 64 * 8, size);   /* (whole longs, as Linux) */
        }
        if (nr >= 0x40 && nr < 0x80 && size >= sizeof(struct input_absinfo))  /* EVIOCGABS */
            return out(arg, &d->abs[nr - 0x40], sizeof(struct input_absinfo), size) < 0 ? -EFAULT : 0;
    } else if (dir == IOC_WRITE) {
        if (nr >= 0xc0 && size >= sizeof(struct input_absinfo)) {          /* EVIOCSABS */
            if (!uvm_range_ok(current, arg, sizeof(struct input_absinfo)))
                return -EFAULT;
            d->abs[nr - 0xc0] = *(struct input_absinfo *)arg;
            return 0;
        }
        switch (nr) {
        case 0x03:                              /* EVIOCSREP: (not kept) */
            return 0;
        case 0x90:                              /* EVIOCGRAB: the argument itself */
            if (arg) {
                if (d->grab)
                    return -EBUSY;
                d->grab = c;
            } else {
                if (d->grab != c)
                    return -EINVAL;
                d->grab = 0;
            }
            return 0;
        case 0x91:                              /* EVIOCREVOKE: the argument itself, 0 */
            if (arg)
                return -EINVAL;
            c->revoked = 1;
            if (d->grab == c)
                d->grab = 0;
            wakeup(&poll_chan);
            return 0;
        case 0xa0:                              /* EVIOCSCLOCKID: through a pointer */
            if (in_int(arg, &v) < 0)
                return -EFAULT;
            if (v != 0 && v != 1 && v != 7)
                return -EINVAL;
            c->clock = v;
            return 0;
        }
    }
    return -EINVAL;
}
