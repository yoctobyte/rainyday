/* Rainyday: input devices and evdev (/dev/input/eventN, major 13, minors
   64 up), as Linux offers them: each reader has its own queue of
   struct input_event; the EVIOC* ioctls describe the device; a grab
   (EVIOCGRAB) gives one reader all the events. Linux is the reference
   (include/uapi/linux/input.h, drivers/input/evdev.c). Also Linux's
   mousedev (drivers/input/mousedev.c, ticket 0047): every mouse, tablet
   or wheel as PS/2 packets, /dev/input/mouseN (minor 32 + N) for one,
   /dev/input/mice (minor 63) and /dev/psaux (10,1) for all of them; and
   /proc/bus/input/devices. */
#include <stdint.h>
#include "input.h"
#include "../uabi.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../kprintf.h"
#include "asm/clock.h"
#include "../nospec.h"

#define NDEV 32                         /* event0 .. event31 */
#define QLEN 128                        /* events a reader may fall behind */
#define KEY_CNT 0x300

struct input_event_k {                  /* struct input_event, as a 64-bit program has it (uabi.h) */
    int64_t sec, usec;
    uint16_t type, code;
    int32_t value;
};

struct input_id {
    uint16_t bustype, vendor, product, version;
};

struct evclient;

struct mdpacket {                       /* mousedev: a device's motion since its last report */
    int dx, dy, dz;
    int x, y;                           /* (an absolute pointer: where, scaled to XRES x YRES) */
    int abs_event;
    unsigned buttons;
};

struct input_dev {
    char name[80];
    struct input_id id;
    uint64_t evbit[1], keybit[KEY_CNT / 64], relbit[1], absbit[1], mscbit[1], ledbit[1], repbit[1], propbit[1],
             swbit[1];
    uint64_t key[KEY_CNT / 64];         /* the keys down now */
    uint64_t led[1];
    uint64_t sw[1];                     /* the switches on now (a lid shut: SW_LID) */
    struct input_absinfo abs[64];
    int num;                            /* eventN; -1 until registered */
    int live;
    int pending;                        /* events since the last SYN_REPORT */
    int readers;
    struct evclient *clients, *grab;
    int mnum;                           /* mouseN, or -1: not one for mousedev */
    struct mdpacket pk;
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
    case EV_SW:  *max = 0x11;    return d->swbit;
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
    d->mnum = -1;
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

static void mouse_name(char *s, int num)        /* "input/mouseN" */
{
    memcpy(s, "input/mouse", 11);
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
    if (d->mnum >= 0) {
        mouse_name(name, d->mnum);
        fs_mknod(fs_ipath(mount_devroot()), name, S_IFCHR | 0660, DEV(13, 32 + d->mnum));
    }
    cred_kernel(0);
}

static void mousedev_connect(struct input_dev *d);
static void mousedev_disconnect(struct input_dev *d);
static void mousedev_event(struct input_dev *d, int type, int code, int value);

void input_make_nodes(void)
{
    struct inode *ip;
    fs_create(fs_ipath(mount_devroot()), "input", S_IFDIR | 0755, &ip);
    fs_mknod(fs_ipath(mount_devroot()), "uinput", S_IFCHR | 0600, DEV_UINPUT);
    fs_mknod(fs_ipath(mount_devroot()), "input/mice", S_IFCHR | 0660, DEV(13, 63));
    fs_mknod(fs_ipath(mount_devroot()), "psaux", S_IFCHR | 0660, DEV_PSAUX);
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
            mousedev_connect(d);
            if (nodes_ready)
                make_node(d);
            sysfs_input_add(i);         /* (before sysfs is up: sysfs_init adds it) */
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
        if (d->mnum >= 0) {
            mouse_name(name, d->mnum);
            fs_unlink(fs_ipath(mount_devroot()), name);
        }
        cred_kernel(0);
    }
    mousedev_disconnect(d);
    sysfs_input_remove(d->num);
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

static void (*console_keys)(struct input_dev *d, int code, int value);

void input_console(void (*keys)(struct input_dev *d, int code, int value))
{
    console_keys = keys;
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
        if (console_keys && code < 0x100 && !d->grab)       /* (BTN_MISC: buttons, not keys) */
            console_keys(d, code, value);
    } else if (type == EV_LED) {
        if (test(d->led, code) == (value != 0))
            return;
        set(d->led, code, value != 0);
    } else if (type == EV_SW) {
        if (test(d->sw, code) == (value != 0))
            return;
        set(d->sw, code, value != 0);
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
    if (d->mnum >= 0 && !d->grab)       /* (a grab: the grabbing reader's alone, as Linux) */
        mousedev_event(d, type, code, value);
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

/* the machine goes to sleep: every key let go, as Linux does (nobody would
   see it happen: a key's release is lost meanwhile). One that is still held
   after comes as pressed again when its keyboard says so */
void input_sleep(void)
{
    for (int i = 0; i < NDEV; i++) {
        struct input_dev *d = devs[i];
        if (!d)
            continue;
        for (int code = 0; code < KEY_CNT; code++)
            if (test(d->key, code))
                input_event(d, EV_KEY, code, 0);
        input_sync(d);
    }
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
    if (n < INPUT_EVENT_SIZE)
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
    while (c->head != c->tail && n - done >= INPUT_EVENT_SIZE) {
        const struct input_event_k *e = &c->q[c->tail++ % QLEN];
        char *b = (char *)buf + done;
        put_word(b, (uint64_t)e->sec);
        put_word(b + UWORD, (uint64_t)e->usec);
        memcpy(b + 2 * UWORD, &e->type, 8);     /* (type, code, value) */
        done += INPUT_EVENT_SIZE;
    }
    return (long)done;
}

/* events written to a device: as if it sent them (an LED, mostly) */
long evdev_write(struct file *f, const void *buf, uint64_t n)
{
    struct evclient *c = f->priv;
    if (gone(c))
        return -ENODEV;
    if (n < INPUT_EVENT_SIZE)
        return -EINVAL;
    uint64_t done = 0;
    for (; n - done >= INPUT_EVENT_SIZE; done += INPUT_EVENT_SIZE) {
        struct input_event_k e;
        memcpy(&e.type, (const char *)buf + done + 2 * UWORD, 8);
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
    if (copy_to_user(arg, src, n))
        return -EFAULT;
    return n;
}

/* a bitmap: an array of the program's longs */
static long out_bits(unsigned long arg, const uint64_t *b, uint32_t have, uint32_t room)
{
    uint64_t v[(KEY_CNT + 63) / 64];
    if (have > sizeof v)
        have = sizeof v;
    for (uint32_t i = 0; i < have / 8; i++)
        v[i] = ubits(b[i]);
    return out(arg, v, have, room);
}

static long out_str(unsigned long arg, const char *s, uint32_t room)
{
    if (!s)
        return -ENOENT;
    return out(arg, s, (uint32_t)strlen(s) + 1, room);
}

static int in_int(unsigned long arg, int *v)
{
    return get_user(*v, arg) ? -EFAULT : 0;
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
        case 0x09: return out_bits(arg, d->propbit, 8, size);
        case 0x18: flush_type(c, EV_KEY); return out_bits(arg, d->key, sizeof d->key, size);
        case 0x19: flush_type(c, EV_LED); return out_bits(arg, d->led, 8, size);
        case 0x1a: {
            flush_type(c, EV_SND);
            uint64_t z = 0;
            return out(arg, &z, 8, size);
        }
        case 0x1b: flush_type(c, EV_SW); return out_bits(arg, d->sw, 8, size);   /* EVIOCGSW */
        case 0x84: { int ff = 0; return out(arg, &ff, 4, size) < 0 ? -EFAULT : 0; }
        }
        if (nr >= 0x20 && nr < 0x40) {          /* EVIOCGBIT(type, len) */
            int max;
            uint64_t *b = bits(d, (int)nr - 0x20, &max);
            uint64_t zero[2] = { 0, 0 };
            if (!b) {                           /* a type it has none of */
                static const uint8_t len[0x20] = { [0x12] = 8, [0x15] = 16, [0x05] = 8 };
                unsigned k = (unsigned)array_index_nospec(nr - 0x20, 0x20);     /* (0163) */
                return out(arg, zero, len[k] ? len[k] : 8, size);
            }
            return out_bits(arg, b, (uint32_t)(max + 63) / 64 * 8, size);   /* (whole longs, as Linux) */
        }
        if (nr >= 0x40 && nr < 0x80 && size >= sizeof(struct input_absinfo))  /* EVIOCGABS */
            return out(arg, &d->abs[array_index_nospec(nr - 0x40, 0x40)], sizeof(struct input_absinfo), size) < 0 ? -EFAULT : 0;
    } else if (dir == IOC_WRITE) {
        if (nr >= 0xc0 && size >= sizeof(struct input_absinfo)) {          /* EVIOCSABS */
            struct input_absinfo a;
            if (copy_from_user(&a, arg, sizeof a))
                return -EFAULT;
            d->abs[array_index_nospec(nr - 0xc0, 0x40)] = a;      /* (0163) */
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

/* ---- mousedev (drivers/input/mousedev.c) ---- */

#define NMOUSE 31                       /* mouse0 .. mouse30; minor 63 is the mix */
#define MD_MIX NMOUSE
#define MD_QLEN 16                      /* packets a reader may fall behind (button changes) */
#define XRES 1024                       /* (Linux's defaults: an absolute pointer's scale) */
#define YRES 768
#define BTN_0 0x100
#define BTN_1 0x101
#define BTN_2 0x102
#define BTN_3 0x103
#define BTN_4 0x104
#define BTN_SIDE 0x113
#define BTN_EXTRA 0x114
#define BTN_FORWARD 0x115
#define BTN_BACK 0x116
#define BTN_TRIGGER 0x120
#define BTN_TOOL_FINGER 0x145
#define BTN_TOUCH 0x14a
#define BTN_STYLUS 0x14b
#define BTN_STYLUS2 0x14c
#define ABS_X 0
#define ABS_Y 1

enum { EMUL_PS2, EMUL_IMPS, EMUL_EXPS };

struct motion {
    int dx, dy, dz;
    unsigned buttons;
};

struct mdclient {
    struct mdclient *next;
    int target;                         /* mouseN, or MD_MIX */
    int gone;                           /* its mouse was unplugged */
    struct motion q[MD_QLEN];
    unsigned head, tail;
    int pos_x, pos_y;
    uint8_t ps2[6];
    uint8_t ready, buffer, bufsiz, imexseq, impsseq, mode;
    unsigned last_buttons;
};

static struct input_dev *mice[NMOUSE];
static struct mdclient *mdclients;
static unsigned mix_buttons;

static int has(const uint64_t *b, int bit) { return test(b, bit); }

/* Linux's mousedev_ids: a mouse (a button, X and Y motion), a wheel, a
   tablet (touch or a button, absolute X and Y). Not a touchpad
   (BTN_TOOL_FINGER): Linux turns its fingers into motion and taps, not
   done here; a joystick's axes are ignored as there. */
static int mousedev_wants(struct input_dev *d)
{
    int key = has(d->evbit, EV_KEY), rel = has(d->evbit, EV_REL), abs = has(d->evbit, EV_ABS);
    if (has(d->keybit, BTN_TOOL_FINGER))
        return 0;
    if (key && rel && has(d->keybit, BTN_LEFT) && has(d->relbit, REL_X) && has(d->relbit, REL_Y))
        return 1;
    if (key && rel && has(d->relbit, REL_WHEEL))
        return 1;
    return key && abs && (has(d->keybit, BTN_TOUCH) || has(d->keybit, BTN_LEFT)) &&
           has(d->absbit, ABS_X) && has(d->absbit, ABS_Y);
}

static void mousedev_connect(struct input_dev *d)
{
    if (!mousedev_wants(d))
        return;
    for (int i = 0; i < NMOUSE; i++)
        if (!mice[i]) {
            mice[i] = d;
            d->mnum = i;
            memset(&d->pk, 0, sizeof d->pk);
            return;
        }
}

static void mousedev_disconnect(struct input_dev *d)
{
    if (d->mnum < 0)
        return;
    for (struct mdclient *c = mdclients; c; c = c->next)
        if (c->target == d->mnum)
            c->gone = 1;
    mice[d->mnum] = 0;
    d->mnum = -1;                       /* (a mix reader keeps the buttons it saw, as Linux) */
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void mousedev_abs(struct input_dev *d, int code, int value)
{
    struct input_absinfo *a = &d->abs[code];
    int res = code == ABS_X ? XRES : YRES;
    int64_t size = (int64_t)a->maximum - a->minimum;
    if (size == 0)
        size = res;
    value = clampi(value, a->minimum, a->maximum);
    int v = (int)(((int64_t)value - a->minimum) * res / size);
    if (code == ABS_X)
        d->pk.x = v;
    else
        d->pk.y = YRES - v;
    d->pk.abs_event = 1;
}

static void mousedev_key(struct input_dev *d, int code, int value)
{
    int i;
    switch (code) {
    case BTN_TOUCH: case BTN_0: case BTN_LEFT:                      i = 0; break;
    case BTN_STYLUS: case BTN_1: case BTN_RIGHT:                    i = 1; break;
    case BTN_2: case BTN_FORWARD: case BTN_STYLUS2: case BTN_MIDDLE: i = 2; break;
    case BTN_3: case BTN_BACK: case BTN_SIDE:                       i = 3; break;
    case BTN_4: case BTN_EXTRA:                                     i = 4; break;
    default: return;
    }
    if (value) {
        d->pk.buttons |= 1u << i;
        mix_buttons |= 1u << i;
    } else {
        d->pk.buttons &= ~(1u << i);
        mix_buttons &= ~(1u << i);
    }
}

/* a report to the readers of one mouse (or the mix): motion added to the
   packet at the head of each one's queue, a new packet where the buttons
   changed */
static void notify(int target, unsigned buttons, const struct mdpacket *pk)
{
    int woke = 0;
    for (struct mdclient *c = mdclients; c; c = c->next) {
        if (c->target != target || c->gone)
            continue;
        struct motion *p = &c->q[c->head];
        if (c->ready && p->buttons != buttons) {
            unsigned nh = (c->head + 1) % MD_QLEN;
            if (nh != c->tail) {
                p = &c->q[c->head = nh];
                memset(p, 0, sizeof *p);
            }
        }
        if (pk->abs_event) {
            p->dx += pk->x - c->pos_x;
            p->dy += pk->y - c->pos_y;
            c->pos_x = pk->x;
            c->pos_y = pk->y;
        }
        c->pos_x = clampi(c->pos_x + pk->dx, 0, XRES);
        c->pos_y = clampi(c->pos_y + pk->dy, 0, YRES);
        p->dx += pk->dx;
        p->dy += pk->dy;
        p->dz += pk->dz;
        p->buttons = buttons;
        if (p->dx || p->dy || p->dz || p->buttons != c->last_buttons)
            c->ready = 1;
        woke |= c->ready;
    }
    if (woke)
        wakeup(&poll_chan);
}

static void mousedev_event(struct input_dev *d, int type, int code, int value)
{
    switch (type) {
    case EV_ABS:
        if (!has(d->keybit, BTN_TRIGGER) && (code == ABS_X || code == ABS_Y))
            mousedev_abs(d, code, value);
        break;
    case EV_REL:
        if (code == REL_X)
            d->pk.dx += value;
        else if (code == REL_Y)
            d->pk.dy -= value;          /* (PS/2: up is positive) */
        else if (code == REL_WHEEL)
            d->pk.dz -= value;
        break;
    case EV_KEY:
        if (value != 2)
            mousedev_key(d, code, value);
        break;
    case EV_SYN:
        if (code == SYN_REPORT) {
            notify(d->mnum, d->pk.buttons, &d->pk);
            notify(MD_MIX, mix_buttons, &d->pk);
            d->pk.dx = d->pk.dy = d->pk.dz = 0;
            d->pk.abs_event = 0;
        }
        break;
    }
}

/* the next packet from the reader's queue: at most 127 of motion each way
   (the rest stays for the next one) */
static void md_packet(struct mdclient *c, uint8_t *ps2)
{
    struct motion *p = &c->q[c->tail];
    int dx = clampi(p->dx, -127, 127), dy = clampi(p->dy, -127, 127), dz;
    p->dx -= dx;
    p->dy -= dy;
    ps2[0] = (uint8_t)(0x08 | ((dx & 0x80) >> 3) | ((dy & 0x80) >> 2) | (p->buttons & 7));
    ps2[1] = (uint8_t)dx;
    ps2[2] = (uint8_t)dy;
    switch (c->mode) {
    case EMUL_EXPS:                     /* IntelliMouse Explorer: a wheel of 4 bits, buttons 4 and 5 */
        dz = clampi(p->dz, -7, 7);
        p->dz -= dz;
        ps2[3] = (uint8_t)((dz & 0x0f) | ((p->buttons & 0x18) << 1));
        c->bufsiz = 4;
        break;
    case EMUL_IMPS:                     /* IntelliMouse: a byte of wheel */
        dz = clampi(p->dz, -127, 127);
        p->dz -= dz;
        ps2[0] |= (uint8_t)(((p->buttons & 0x10) >> 3) | ((p->buttons & 0x08) >> 1));
        ps2[3] = (uint8_t)dz;
        c->bufsiz = 4;
        break;
    default:                            /* plain PS/2 */
        p->dz = 0;
        ps2[0] |= (uint8_t)(((p->buttons & 0x10) >> 3) | ((p->buttons & 0x08) >> 1));
        c->bufsiz = 3;
        break;
    }
    if (!p->dx && !p->dy && !p->dz) {
        if (c->tail == c->head) {
            c->ready = 0;
            c->last_buttons = p->buttons;
        } else {
            c->tail = (c->tail + 1) % MD_QLEN;
        }
    }
}

/* a byte the client sent to "the mouse": acknowledged (0xFA), and answered
   as a PS/2 mouse would */
static void md_command(struct mdclient *c, uint8_t cmd)
{
    static const uint8_t imps[6] = { 0xf3, 200, 0xf3, 100, 0xf3, 80 };
    static const uint8_t imex[6] = { 0xf3, 200, 0xf3, 200, 0xf3, 80 };
    if (cmd == imex[c->imexseq]) {
        if (++c->imexseq == 6) {
            c->imexseq = 0;
            c->mode = EMUL_EXPS;
        }
    } else {
        c->imexseq = 0;
    }
    if (cmd == imps[c->impsseq]) {
        if (++c->impsseq == 6) {
            c->impsseq = 0;
            c->mode = EMUL_IMPS;
        }
    } else {
        c->impsseq = 0;
    }
    c->ps2[0] = 0xfa;
    switch (cmd) {
    case 0xeb:                          /* poll */
        md_packet(c, &c->ps2[1]);
        c->bufsiz++;
        break;
    case 0xf2:                          /* get ID */
        c->ps2[1] = c->mode == EMUL_EXPS ? 4 : c->mode == EMUL_IMPS ? 3 : 0;
        c->bufsiz = 2;
        break;
    case 0xe9:                          /* get info */
        c->ps2[1] = 0x60;
        c->ps2[2] = 3;
        c->ps2[3] = 200;
        c->bufsiz = 4;
        break;
    case 0xff:                          /* reset */
        c->impsseq = c->imexseq = 0;
        c->mode = EMUL_PS2;
        c->ps2[1] = 0xaa;
        c->ps2[2] = 0;
        c->bufsiz = 3;
        break;
    default:
        c->bufsiz = 1;
        break;
    }
    c->buffer = c->bufsiz;
}

int mousedev_open(uint32_t rdev, struct file **out, int flags)
{
    int target;
    if (rdev == DEV_PSAUX || rdev == DEV(13, 63))
        target = MD_MIX;
    else if ((rdev & 0xFF) >= 32 && (rdev & 0xFF) < 32 + NMOUSE && mice[(rdev & 0xFF) - 32])
        target = (int)(rdev & 0xFF) - 32;
    else
        return -ENODEV;
    struct mdclient *c = kzalloc(sizeof *c);
    if (!c)
        return -ENOMEM;
    struct file *f = file_new(FILE_MOUSEDEV, flags);
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    c->target = target;
    c->pos_x = XRES / 2;                /* (a new reader's pointer: the middle of the screen) */
    c->pos_y = YRES / 2;
    c->next = mdclients;
    mdclients = c;
    f->priv = c;
    *out = f;
    return 0;
}

void mousedev_close(struct file *f)
{
    struct mdclient *c = f->priv;
    for (struct mdclient **pp = &mdclients; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    kfree(c);
}

int mousedev_poll(struct file *f)
{
    struct mdclient *c = f->priv;
    if (c->gone)
        return POLLHUP | POLLERR;
    return POLLOUT | (c->ready || c->buffer ? POLLIN : 0);
}

long mousedev_read(struct file *f, void *buf, uint64_t n)
{
    struct mdclient *c = f->priv;
    if (!c->ready && !c->buffer && !c->gone && (f->flags & O_NONBLOCK))
        return -EAGAIN;
    while (!c->gone && !c->ready && !c->buffer)
        if (sleep_until(&poll_chan, 0) < 0)
            return -EINTR;
    if (c->gone)
        return -ENODEV;
    if (!c->buffer && c->ready) {
        md_packet(c, c->ps2);
        c->buffer = c->bufsiz;
    }
    if (n > c->buffer)
        n = c->buffer;
    memcpy(buf, c->ps2 + c->bufsiz - c->buffer, n);
    c->buffer = (uint8_t)(c->buffer - n);
    return (long)n;
}

long mousedev_write(struct file *f, const void *buf, uint64_t n)
{
    struct mdclient *c = f->priv;
    for (uint64_t i = 0; i < n; i++)
        md_command(c, ((const uint8_t *)buf)[i]);
    wakeup(&poll_chan);
    return (long)n;
}

/* ---- /proc/bus/input/devices ---- */

/* a bitmap as Linux prints it: the program's longs, the highest first */
static long sbits(char *buf, long len, size_t n, const uint64_t *b, int max)
{
    int skip = 1, bits = UWORD * 8;
    for (int i = (max + bits - 1) / bits - 1; i >= 0; i--) {
        uint64_t w = UWORD == 8 ? b[i] : (uint32_t)(b[i / 2] >> (i % 2 * 32));
        if (skip && !w)
            continue;
        skip = 0;
        if (len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len, "%llx%s", (unsigned long long)w, i > 0 ? " " : "");
    }
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "%s", skip ? "0" : "");
    return len;
}

static long put_bitmap(char *buf, long len, size_t n, const char *name, const uint64_t *b, int max)
{
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "B: %s=", name);
    len = sbits(buf, len, n, b, max);
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "\n");
    return len;
}

/* ---- sysfs (fs/sysfs.c): devices/virtual/input/inputN and its eventN, as Linux's input core lays them out
   (what udev's input_id reads: the capabilities, properties and id files; and inputN's uevent) ---- */

static long line_bits(char *buf, long len, size_t n, const char *name, const uint64_t *b, int max)
{
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "%s=", name);
    len = sbits(buf, len, n, b, max);
    if (len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "\n");
    return len;
}

int input_exists(int i)
{
    return i >= 0 && i < NDEV && devs[i];
}

long input_sysfs(int i, int what, char *buf, size_t n)
{
    struct input_dev *d = input_exists(i) ? devs[i] : 0;
    if (!d)
        return -ENODEV;
    long len = 0;
    switch (what) {
    case INSYS_NAME:
        len = ksnprintf(buf, n, "%s\n", d->name);
        break;
    case INSYS_UEVENT:
        len = ksnprintf(buf, n, "PRODUCT=%x/%x/%x/%x\nNAME=\"%s\"\nPHYS=\"\"\nUNIQ=\"\"\n", d->id.bustype, d->id.vendor,
                        d->id.product, d->id.version, d->name);
        len = line_bits(buf, len, n, "PROP", d->propbit, 0x20);
        len = line_bits(buf, len, n, "EV", d->evbit, 0x20);
        if (has(d->evbit, EV_KEY))
            len = line_bits(buf, len, n, "KEY", d->keybit, KEY_CNT);
        if (has(d->evbit, EV_REL))
            len = line_bits(buf, len, n, "REL", d->relbit, 0x10);
        if (has(d->evbit, EV_ABS))
            len = line_bits(buf, len, n, "ABS", d->absbit, 0x40);
        if (has(d->evbit, EV_MSC))
            len = line_bits(buf, len, n, "MSC", d->mscbit, 0x08);
        if (has(d->evbit, EV_LED))
            len = line_bits(buf, len, n, "LED", d->ledbit, 0x10);
        if (has(d->evbit, EV_SW))
            len = line_bits(buf, len, n, "SW", d->swbit, 0x11);
        break;
    case INSYS_PROPERTIES:
        len = sbits(buf, 0, n, d->propbit, 0x20);
        break;
    case INSYS_CAP_EV: case INSYS_CAP_KEY: case INSYS_CAP_REL: case INSYS_CAP_ABS: case INSYS_CAP_MSC:
    case INSYS_CAP_LED: case INSYS_CAP_SW: {
        static const int max[] = { 0x20, KEY_CNT, 0x10, 0x40, 0x08, 0x10, 0x11 };
        const uint64_t *b[] = { d->evbit, d->keybit, d->relbit, d->absbit, d->mscbit, d->ledbit, d->swbit };
        len = sbits(buf, 0, n, b[what - INSYS_CAP_EV], max[what - INSYS_CAP_EV]);
        break;
    }
    case INSYS_BUSTYPE: case INSYS_VENDOR: case INSYS_PRODUCT: case INSYS_VERSION: {
        uint16_t v[] = { d->id.bustype, d->id.vendor, d->id.product, d->id.version };
        len = ksnprintf(buf, n, "%04x", v[what - INSYS_BUSTYPE]);
        break;
    }
    case INSYS_EV_UEVENT:
        len = ksnprintf(buf, n, "MAJOR=13\nMINOR=%d\nDEVNAME=input/event%d\n", 64 + i, i);
        return len < (long)n ? len : (long)n;
    case INSYS_EV_DEV:
        len = ksnprintf(buf, n, "13:%d\n", 64 + i);
        return len < (long)n ? len : (long)n;
    case INSYS_PHYS:
    case INSYS_UNIQ:
        len = ksnprintf(buf, n, "\n");
        return len < (long)n ? len : (long)n;
    default:
        return -EINVAL;
    }
    if (what != INSYS_UEVENT && what != INSYS_NAME && len < (long)n)
        len += ksnprintf(buf + len, n - (size_t)len, "\n");
    return len < (long)n ? len : (long)n;
}

/* Linux's format; the handlers as Linux names them: mouseN (mousedev),
   kbd (a device with keys, below the buttons), eventN */
long input_proc_devices(char *buf, size_t n)
{
    long len = 0;
    for (int i = 0; i < NDEV; i++) {
        struct input_dev *d = devs[i];
        if (!d)
            continue;
        int kbd = 0;
        for (int k = 1; k < BTN_0 && !kbd; k++)
            kbd = has(d->keybit, k);
        char mouse[16] = "";
        if (d->mnum >= 0)
            ksnprintf(mouse, sizeof mouse, "mouse%d ", d->mnum);
        if (len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len,
                             "I: Bus=%04x Vendor=%04x Product=%04x Version=%04x\n"
                             "N: Name=\"%s\"\nP: Phys=\nS: Sysfs=/devices/virtual/input/input%d\nU: Uniq=\n"
                             "H: Handlers=%s%s%sevent%d %s\n",
                             d->id.bustype, d->id.vendor, d->id.product, d->id.version, d->name, i,
                             kbd ? "sysrq kbd " : "", mouse, "", i, kbd && has(d->evbit, EV_LED) ? "leds " : "");
        len = put_bitmap(buf, len, n, "PROP", d->propbit, 0x20);
        len = put_bitmap(buf, len, n, "EV", d->evbit, 0x20);
        if (has(d->evbit, EV_KEY))
            len = put_bitmap(buf, len, n, "KEY", d->keybit, KEY_CNT);
        if (has(d->evbit, EV_REL))
            len = put_bitmap(buf, len, n, "REL", d->relbit, 0x10);
        if (has(d->evbit, EV_SW))
            len = put_bitmap(buf, len, n, "SW", d->swbit, 0x11);
        if (has(d->evbit, EV_ABS))
            len = put_bitmap(buf, len, n, "ABS", d->absbit, 0x40);
        if (has(d->evbit, EV_MSC))
            len = put_bitmap(buf, len, n, "MSC", d->mscbit, 0x08);
        if (has(d->evbit, EV_LED))
            len = put_bitmap(buf, len, n, "LED", d->ledbit, 0x10);
        if (len < (long)n)
            len += ksnprintf(buf + len, n - (size_t)len, "\n");
    }
    return len < (long)n ? len : (long)n;
}
