/* acm: see acm.h. Written from the USB Communications Class specification
   (CDC 1.2) and its PSTN subclass (Abstract Control Model): the
   communication interface (class 2, subclass 2) with its Union functional
   descriptor (the data interface) and a notification endpoint
   (SERIAL_STATE: the device's DCD, DSR, RI); the data interface (class 10)
   with a bulk pair; SET_LINE_CODING (rate, stop bits, parity, data bits)
   and SET_CONTROL_LINE_STATE (DTR, RTS) when the tty's program sets them.
   The lines are not touched before a program does: an ESP32's DTR and RTS
   are its reset and boot pins. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include "acm.h"

#define TTYHOST_ALIAS 0x54E0
#define TTYHOST_NEW 0x54E1
#define TIOCPKT_IOCTL_ 64
#define TCGETS2_ 0x802C542AUL           /* _IOR('T', 0x2A, struct termios2) */
#define TIOCMGET_ 0x5415
#define TIOCMSET_ 0x5418
#define RX_LEN 512

struct termios2_ {
    uint32_t iflag, oflag, cflag, lflag;
    uint8_t line, cc[19];
    uint32_t ispeed, ospeed;
};

struct port {
    struct usbdev *u;
    int ctl_if, ep_in, ep_out, ep_notify, mps_out;
    int fd;                             /* the tty's master */
    int num;                            /* ttyACM<num> */
    uint8_t coding[7];                  /* the line coding last sent */
    int lines;                          /* DTR, RTS last sent; -1: none yet */
    uint64_t tx_fail;
};

static struct port *ports[ACM_MAX];
static int factory = -1;

int acm_preopen(void)
{
    if (factory < 0)
        factory = open("/dev/tty-host", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    return factory < 0 ? -1 : 0;
}

static struct port *by_dev(struct usbdev *u)
{
    for (int i = 0; i < ACM_MAX; i++)
        if (ports[i] && ports[i]->u == u)
            return ports[i];
    return 0;
}

/* the tty's settings to the device: line coding and DTR/RTS, as changed */
static void settings(struct port *a)
{
    struct termios2_ t;
    if (ioctl(a->fd, TCGETS2_, &t) == 0) {
        uint32_t rate = t.ospeed ? t.ospeed : 9600;
        int bits = 5 + (int)((t.cflag >> 4) & 3);           /* CSIZE: CS5..CS8 */
        uint8_t c[7] = { (uint8_t)rate, (uint8_t)(rate >> 8), (uint8_t)(rate >> 16), (uint8_t)(rate >> 24),
                         (uint8_t)((t.cflag & 0x40) ? 2 : 0),                    /* CSTOPB: 2 stop bits */
                         (uint8_t)(!(t.cflag & 0x100) ? 0 : (t.cflag & 0x200) ? 1 : 2),  /* none, odd, even */
                         (uint8_t)bits };
        if (memcmp(c, a->coding, sizeof c)) {
            memcpy(a->coding, c, sizeof c);
            usbdev_control(a->u, 0x21, 0x20, 0, a->ctl_if, c, 7);   /* SET_LINE_CODING */
        }
    }
    int m = 0;
    if (ioctl(a->fd, TIOCMGET_, &m) == 0) {
        int lines = ((m & 0x002) ? 1 : 0) | ((m & 0x004) ? 2 : 0);   /* TIOCM_DTR, TIOCM_RTS */
        if (lines != a->lines) {
            a->lines = lines;
            usbdev_control(a->u, 0x21, 0x22, lines, a->ctl_if, 0, 0);   /* SET_CONTROL_LINE_STATE */
        }
    }
}

int acm_attach(struct usbdev *u)
{
    int len;
    const uint8_t *c = usbdev_config_desc(u, &len);
    int ctl_if = -1, data_if = -1, in_ctl = 0;
    const uint8_t *notify = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4 && p[0] >= 9) {
            in_ctl = ctl_if < 0 && p[5] == 2 && p[6] == 2;
            if (in_ctl)
                ctl_if = p[2];
            else if (ctl_if >= 0 && data_if >= 0)
                break;
        } else if (in_ctl && p[1] == 0x24 && p[0] >= 5 && p[2] == 6) {
            data_if = p[4];             /* Union: the first subordinate */
        } else if (in_ctl && p[1] == 5 && p[0] >= 7 && (p[2] & 0x80) && (p[3] & 3) == 3) {
            notify = p;
        }
    }
    if (ctl_if < 0)
        return 0;
    if (data_if < 0)
        data_if = ctl_if + 1;           /* (no Union: the next one, as Linux guesses) */
    const uint8_t *in = 0, *out = 0, *in_c = 0, *out_c = 0, *last = 0;
    int in_data = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4 && p[0] >= 9) {
            if (in && out)
                break;
            in_data = p[2] == data_if && p[5] == 0x0A;
        } else if (in_data && p[1] == 5 && p[0] >= 7 && (p[3] & 3) == 2) {
            last = p;
            if (p[2] & 0x80)
                in = p;
            else
                out = p;
        } else if (in_data && p[1] == 0x30 && p[0] >= 6 && last) {
            if (last == in)
                in_c = p;
            else
                out_c = p;
        }
    }
    if (!in || !out)
        return 0;
    int slot = -1;
    for (int i = 0; i < ACM_MAX && slot < 0; i++)
        if (!ports[i])
            slot = i;
    if (slot < 0 || factory < 0) {
        fprintf(stderr, "usbhid: port %d: a serial port (CDC-ACM): %s\n", usbdev_port(u),
                factory < 0 ? "no /dev/tty-host" : "too many");
        return 0;
    }
    struct port *a = calloc(1, sizeof *a);
    if (!a)
        return 0;
    a->u = u;
    a->ctl_if = ctl_if;
    a->ep_in = in[2];
    a->ep_out = out[2];
    a->ep_notify = notify ? notify[2] : -1;
    a->mps_out = (out[4] | out[5] << 8) & 0x7FF;
    a->lines = -1;
    char prefix[16] = "ttyACM";
    const char *why = 0;
    a->fd = ioctl(factory, TTYHOST_NEW, O_NONBLOCK | O_CLOEXEC);
    if (a->fd < 0)
        why = "no tty";
    else if ((a->num = ioctl(a->fd, TTYHOST_ALIAS, prefix)) < 0)
        why = "no ttyACM name";
    else if (usbdev_bulk_open(u, out, out_c) < 0)
        why = "its bulk-OUT endpoint";
    else if (usbdev_bulk_in_stream(u, in, in_c, RX_LEN) < 0)
        why = errno == ENOSYS ? "receiving needs an xHCI controller (or usbfs) so far" : "its bulk-IN endpoint";
    if (why) {
        fprintf(stderr, "usbhid: port %d: a serial port (CDC-ACM): %s\n", usbdev_port(u), why);
        if (a->fd >= 0)
            close(a->fd);
        free(a);
        return 0;
    }
    if (notify)
        usbdev_interrupt_in(u, notify);
    ports[slot] = a;
    printf("usbhid: port %d: serial port (CDC-ACM), ttyACM%d\n", usbdev_port(u), a->num);
    return 1;
}

void acm_detach(struct usbdev *u)
{
    for (int i = 0; i < ACM_MAX; i++)
        if (ports[i] && ports[i]->u == u) {
            printf("usbhid: port %d: ttyACM%d gone\n", usbdev_port(u), ports[i]->num);
            close(ports[i]->fd);        /* (the name goes, its programs see a hangup) */
            free(ports[i]);
            ports[i] = 0;
        }
}

int acm_report(struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    struct port *a = by_dev(u);
    if (!a)
        return 0;
    if (ep == a->ep_in) {
        if (len > 0 && write(a->fd, buf, (size_t)len) < 0 && errno != EAGAIN)
            fprintf(stderr, "usbhid: ttyACM%d: in: %s\n", a->num, strerror(errno));
        return 1;
    }
    if (ep == a->ep_notify) {
        /* bmRequestType 0xA1, SERIAL_STATE (0x20), 2 bytes: DCD bit 0, DSR bit 1, RI bit 3 */
        if (len >= 10 && buf[0] == 0xA1 && buf[1] == 0x20) {
            int s = buf[8], m = ((s & 1) ? 0x040 : 0) | ((s & 2) ? 0x100 : 0) | ((s & 8) ? 0x080 : 0);
            int cur = 0;
            ioctl(a->fd, TIOCMGET_, &cur);
            m |= cur & 0x006;           /* (the program's DTR and RTS stay) */
            ioctl(a->fd, TIOCMSET_, &m);
        }
        return 1;
    }
    return 0;
}

int acm_fds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < ACM_MAX && n < max; i++)
        if (ports[i]) {
            p[n].fd = ports[i]->fd;
            p[n].events = POLLIN;
            p[n].revents = 0;
            n++;
        }
    return n;
}

void acm_serve(int fd)
{
    struct port *a = 0;
    for (int i = 0; i < ACM_MAX && !a; i++)
        if (ports[i] && ports[i]->fd == fd)
            a = ports[i];
    if (!a)
        return;
    uint8_t b[4097];
    for (int k = 0; k < 16; k++) {
        ssize_t n = read(fd, b, sizeof b);
        if (n <= 0)
            return;
        if (b[0] & TIOCPKT_IOCTL_) {
            settings(a);
            continue;
        }
        if (b[0] || n < 2)
            continue;                   /* (flush and flow-control notes: nothing to pass on) */
        int stalled, len = (int)n - 1;
        int r = usbdev_bulk(a->u, a->ep_out, b + 1, len, 1000, &stalled);
        if (r == len && a->mps_out && len % a->mps_out == 0)
            usbdev_bulk(a->u, a->ep_out, b + 1, 0, 1000, &stalled);     /* (a zero-length packet ends it) */
        if (r != len) {
            if (stalled)
                usbdev_clear_halt(a->u, a->ep_out);
            if (a->tx_fail++ == 0)
                fprintf(stderr, "usbhid: ttyACM%d: out failed%s\n", a->num, stalled ? " (stalled)" : "");
        }
    }
}
