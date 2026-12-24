/* usbhid: a userland driver for USB keyboards, mice, tablets, storage and
   network adapters on an xHCI, EHCI, OHCI or UHCI controller given to the device gate (vfio-pci.ids=...). Each HID
   interface becomes an input device through /dev/uinput, named as the
   device names itself; each USB disk a block device, /dev/nbdN (storage.c,
   through a small helper that keeps the right to make them: nbdkeeper);
   each CDC-ECM network adapter an Ethernet interface, eth%d (ether.c, a
   TAP the same helper makes; on xHCI so far).
   Runs on Rainyday and on Linux.

   usbhid [-v] [-w] [-c CLASSES] [-u USER] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first USB controller
   (xHCI, class 0c0330; EHCI, 0c0320; OHCI, 0c0310; UHCI, 0c0300) in /dev/vfio that nobody else
   holds: one usbhid per controller, each started the same way.
   -u USER (a name in /etc/passwd, or UID[:GID]): once the controller is
   ours (and the DMA memory and /dev/uinput handles it will need are
   taken), confined (lib/confine.c): an empty read-only root in a mount
   namespace of its own, that user, no new privileges, and a seccomp
   filter of only what driving it takes (anything else: EPERM):
     I/O on what it holds    read write writev close lseek pread64 pwrite64
                             ioctl (vfio, uinput) poll ppoll
     (a Raspberry Pi's       timerfd_settime)
     memory                  mmap munmap mprotect madvise brk
     threads, time, signals  futex nanosleep clock_nanosleep clock_gettime
                             rt_sigaction rt_sigprocmask rt_sigreturn
                             restart_syscall getpid gettid tgkill (its own
                             threads only: abort and raise)
     the C library           fstat newfstatat (stdio), exit exit_group
     disks, network adapters socketpair sendmsg recvfrom recvmsg (to and
                             from its helper, nbdkeeper)
   (both C libraries' calls where they differ: glibc's poll, nanosleep
   through clock_nanosleep, fstat through newfstatat; pxx's ppoll, ...).
   Instances share the user; the filter keeps them from signalling one
   another, and nothing on the list reaches another process.
   -c CLASSES: only these class drivers (a comma list of hid, storage,
   net, serial, video, sound; default all), so that streaming ones run in a
   process of their own: one class driver's synchronous waits (a card
   reader's medium polled) never stall another's stream, and each is
   isolated from the rest. Interfaces are claimed by whoever drives them,
   so instances with different classes share the devices.
   -v: the HID fields found, and each report. -w: run under init's
   respawn: with no controller, wait for ever instead of exiting (and
   after a failure, wait 5 s before exiting).
   SIGTERM or SIGINT: stop the controller, remove the devices, exit. */
#define _GNU_SOURCE
#include "../lib/uinputdev.h"
#include "../lib/usbfs.h"
#include "acm.h"
#include "uac.h"
#include "../lib/alsa.h"
#include "uvc.h"
#include "../lib/vfiodev.h"
#include "../lib/nbdkeeper.h"
#include "../lib/confine.h"
#include "hid.h"
#include "storage.h"
#include "ether.h"
#include "../lib/usb.h"
#include <dirent.h>
#include <stddef.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_IFACES 4

struct iface {
    int ep;                             /* its interrupt endpoint (address) */
    struct hid hid;
    struct uinputdev *in;
};

struct dev {
    struct iface i[MAX_IFACES];
    int n;
};

static volatile sig_atomic_t stop;
static int verbose;                     /* -v: the fields found, and each report */
static int wait_mode;                   /* -w: under init's respawn */
static void on_signal(int s) { (void)s; stop = 1; }

static void emit(void *arg, int type, int code, int value) { uinputdev_event(arg, type, code, value); }

enum { C_HID = 1, C_STORAGE = 2, C_NET = 4, C_SERIAL = 8, C_VIDEO = 16, C_SOUND = 32, C_ALL = 63 };
static int classes = C_ALL;             /* -c */

static int parse_classes(const char *s)
{
    static const struct { const char *n; int c; } k[] = {
        { "hid", C_HID }, { "storage", C_STORAGE }, { "net", C_NET }, { "serial", C_SERIAL }, { "video", C_VIDEO }, { "sound", C_SOUND } };
    int m = 0;
    while (*s) {
        size_t l = strcspn(s, ",");
        int found = 0;
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++)
            if (strlen(k[i].n) == l && !strncmp(s, k[i].n, l)) {
                m |= k[i].c;
                found = 1;
            }
        if (!found)
            return -1;
        s += l + (s[l] == ',');
    }
    return m;
}

static void attach(struct usbhc *x, struct usbdev *u)
{
    (void)x;
    if (classes & C_STORAGE)
        storage_attach(u);              /* (its storage interface, if any; HID ones below) */
    if (classes & C_NET)
        ether_attach(u);                /* (its network function, if any) */
    if (classes & C_SERIAL)
        acm_attach(u);                  /* (its serial port, if any) */
    if (classes & C_VIDEO)
        uvc_attach(u);                  /* (its camera, if any) */
    if (classes & C_SOUND)
        uac_attach(u);                  /* (its sound card, if any) */
    if (!(classes & C_HID))
        return;
    const uint8_t *dd = usbdev_device_desc(u);
    int len;
    const uint8_t *c = usbdev_config_desc(u, &len);
    char name[80];
    if (usbdev_string(u, dd[15], name, sizeof name) <= 0)
        snprintf(name, sizeof name, "USB HID %04x:%04x", dd[8] | dd[9] << 8, dd[10] | dd[11] << 8);
    struct dev *v = calloc(1, sizeof *v);
    if (!v)
        return;
    usbdev_set_priv(u, v);
    /* the descriptors: interface (4), HID (0x21), endpoint (5), in that order */
    const uint8_t *ifd = 0;
    int report_len = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4) {
            ifd = p[0] >= 9 && p[5] == 3 ? p : 0;      /* class HID (a whole interface descriptor: 0038) */
            report_len = 0;
        } else if (p[1] == 0x21 && ifd && p[0] >= 9) {
            report_len = p[7] | p[8] << 8;
        } else if (p[1] == 5 && p[0] >= 7 && ifd && report_len && (p[2] & 0x80) && (p[3] & 3) == 3 && v->n < MAX_IFACES) {
            struct iface *f = &v->i[v->n];
            int num = ifd[2], boot = ifd[6] == 1;
            ifd = 0;                    /* (one interrupt-IN endpoint per interface) */
            uint8_t *rd = malloc((size_t)report_len);
            if (!rd)
                continue;
            usbdev_control(u, 0x21, 0x0A, 0, num, 0, 0);       /* SET_IDLE: only changes */
            if (boot)
                usbdev_control(u, 0x21, 0x0B, 1, num, 0, 0);   /* SET_PROTOCOL: report */
            int ok = usbdev_control(u, 0x81, 6, 0x2200, num, rd, report_len) >= 0
                     && hid_parse(&f->hid, rd, report_len) == 0;
            free(rd);
            if (!ok)
                continue;
            enum uinput_kind kind = f->hid.abs_xy ? UINPUT_TABLET : f->hid.rel_xy ? UINPUT_MOUSE : UINPUT_KEYBOARD;
            f->in = uinputdev_new(kind, name, (uint16_t)(dd[8] | dd[9] << 8), (uint16_t)(dd[10] | dd[11] << 8),
                                  f->hid.abs_max);
            if (!f->in) {
                fprintf(stderr, "usbhid: %s: no input device: %s\n", name, strerror(errno));
                continue;
            }
            f->ep = p[2];
            if (usbdev_interrupt_in(u, p) < 0) {
                uinputdev_free(f->in);
                continue;
            }
            for (int k = 0; verbose && k < f->hid.n; k++) {
                struct hid_field *h = &f->hid.f[k];
                printf("usbhid:   field page %x usage %x-%x id %d bit %d size %d count %d %s%s\n", h->page, h->usage,
                       h->usage_max, h->id, h->bit, h->size, h->count, h->array ? "array" : "var",
                       h->relative ? " rel" : "");
            }
            printf("usbhid: port %d: %s (%s)\n", usbdev_port(u), name,
                   kind == UINPUT_TABLET ? "tablet" : kind == UINPUT_MOUSE ? "mouse" : "keyboard");
            v->n++;
        }
    }
}

static void report(struct usbhc *x, struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    (void)x;
    if (uvc_report(u, ep, buf, len) || uac_report(u, ep, buf, len) || ether_report(u, ep, buf, len) || acm_report(u, ep, buf, len))
        return;
    struct dev *v = usbdev_priv(u);
    for (int i = 0; v && i < v->n; i++)
        if (v->i[i].ep == ep) {
            if (verbose) {
                printf("usbhid: port %d ep %#x:", usbdev_port(u), ep);
                for (int k = 0; k < len; k++)
                    printf(" %02x", buf[k]);
                printf("\n");
            }
            hid_report(&v->i[i].hid, buf, len, emit, v->i[i].in);
            uinputdev_sync(v->i[i].in);
        }
}

static void detach(struct usbhc *x, struct usbdev *u)
{
    (void)x;
    storage_detach(u);
    acm_detach(u);
    uvc_detach(u);
    uac_detach(u);
    ether_detach(u);
    struct dev *v = usbdev_priv(u);
    if (!v)
        return;
    for (int i = 0; i < v->n; i++)
        uinputdev_free(v->i[i].in);
    if (v->n)
        printf("usbhid: port %d: gone\n", usbdev_port(u));
    free(v);
    usbdev_set_priv(u, 0);
}

/* the first USB controller in /dev/vfio that we can have */
static struct vfiodev *find_usb_once(const char **why, int *busy)
{
    DIR *dir = opendir("/dev/vfio");
    struct dirent *e;
    struct vfiodev *d = 0;
    *busy = 0;
    *why = "no USB controller in /dev/vfio";
    while (dir && !d && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "vfio"))
            continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/vfio/%s", e->d_name);
        const char *w;
        if (!(d = vfiodev_open(path, 0, &w))) {
            if (errno == EBUSY)
                *busy = 1;              /* (another driver has it, perhaps only to look) */
            if (verbose)
                fprintf(stderr, "usbhid: %s: %s: %s\n", path, w, strerror(errno));
            continue;
        }
        if (!usbhc_is_usb(d)) {
            vfiodev_close(d);
            d = 0;
        }
    }
    if (dir)
        closedir(dir);
    errno = d ? 0 : ENODEV;
    return d;
}

/* The same, again while a group was busy, in -w mode: drivers that init
   starts together each open every group to look at its class, and a
   group opens once, so the one we want may be busy for a moment. Ten
   tries a second apart; a group busy for longer has its driver. */
static struct vfiodev *find_usb(const char **why, int patient)
{
    for (int i = 0;; i++) {
        int busy;
        struct vfiodev *d = find_usb_once(why, &busy);
        if (d || !busy || !patient || i == 10)
            return d;
        sleep(1);
    }
}

/* (a 32-bit CPU's calls for the same, with 64-bit times, offsets and file sizes) */
#ifdef SYS_clock_gettime64
#define SYS_FSTATAT SYS_fstatat64
#define SYS_32 SYS_clock_gettime64, SYS_clock_nanosleep_time64, SYS_ppoll_time64, SYS_futex_time64, SYS_timerfd_settime64, \
               SYS_mmap2, SYS__llseek, SYS_fstat64, SYS_ftruncate64, SYS_statx, SYS_recv, SYS_send, SYS_fcntl64,
#else
#define SYS_FSTATAT SYS_newfstatat
#define SYS_32
#endif
#ifndef SYS_mmap
#define SYS_mmap SYS_mmap2
#endif
#ifndef SYS_open                        /* (the newer 64-bit CPUs' have only openat, getdents64, ppoll) */
#define SYS_open SYS_openat
#define SYS_getdents SYS_getdents64
#define SYS_poll SYS_ppoll
#endif

/* the system calls driving the controller takes (the list in the header) */
static const int allowed[] = {
    SYS_32 SYS_timerfd_settime,                    /* (dwc2: when an endpoint is asked next) */
    SYS_read, SYS_write, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64, SYS_ioctl, SYS_poll,
    SYS_ppoll, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex,
    SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_restart_syscall,
    SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_fstat, SYS_FSTATAT, SYS_exit, SYS_exit_group,
    SYS_socketpair, SYS_sendmsg, SYS_recvfrom,     /* (storage: a disk's socket, handed to nbdkeeper) */
    SYS_recvmsg,                                   /* (ether: a TAP's descriptor, from nbdkeeper) */
    SYS_memfd_create, SYS_ftruncate,               /* (uvc: a camera's buffers) */
};

/* give up root: the DMA memory and uinput handles it will need taken
   first, then the user's ids, no new privileges, the filter */
static int drop(struct vfiodev *d, const char *user)
{
    if (classes & C_SERIAL)
        acm_preopen();
    if (classes & C_VIDEO)
        uvc_preopen();
    if (classes & C_SOUND)
        uac_preopen();
    if (vfiodev_dma_reserve(d, 4u << 20) < 0 || uinputdev_preopen(8) < 0) {
        fprintf(stderr, "usbhid: DMA memory or /dev/uinput: %s\n", strerror(errno));
        return -1;
    }
    return confine_become("usbhid", user, allowed, (int)(sizeof allowed / sizeof allowed[0]));
}

static int fail(void);
static int serve(struct usbhc *x, int polled);

/* -b: the devices through the kernel's usbfs (/dev/bus/usb, or ROOT),
   another process driving the controller (rumpusb: ticket 0089). It opens
   device nodes as they come, so it is confined around them: a root of its
   own with only ROOT (writable) and /sys (read-only) in it, every
   capability gone (root's ids kept: the nodes are root's, 0660), no new
   privileges, and the list below the vfio one's plus what finding devices
   takes (openat, getdents64). */
static const int allowed_bus[] = {
    SYS_32
    SYS_read, SYS_write, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64, SYS_ioctl, SYS_poll,
    SYS_ppoll, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex,
    SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_restart_syscall,
    SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_fstat, SYS_FSTATAT, SYS_exit, SYS_exit_group,
    SYS_socketpair, SYS_sendmsg, SYS_recvfrom, SYS_recvmsg,
    SYS_openat, SYS_open, SYS_getdents64, SYS_getdents, SYS_fcntl,
    SYS_memfd_create, SYS_ftruncate,               /* (uvc: a camera's buffers) */
};

static int run_usbfs(const struct usb_ops *ops, const char *root)
{
    const char *why = "";
    const char *dir = root ? root : "/dev/bus/usb";
    struct stat st;
    while (stat(dir, &st) < 0 && wait_mode && !stop)
        sleep(1);                       /* (rumpusb not up yet) */
    const char *rw[] = { dir, 0 }, *ro[] = { "/sys", 0 };
    if (uinputdev_preopen(8) < 0) {
        fprintf(stderr, "usbhid: /dev/uinput: %s\n", strerror(errno));
        return fail();
    }
    if (classes & C_SERIAL)
        acm_preopen();                  /* (serial ports' ttys: none without it) */
    if (classes & C_VIDEO)
        uvc_preopen();                  /* (cameras' /dev/videoN: likewise) */
    if (classes & C_SOUND)
        uac_preopen();                  /* (sound cards' /dev/snd: likewise) */
    if (!getenv("USBHID_UNCONFINED")) {     /* (for debugging by hand only) */
        if (confine_root_with(rw, ro) < 0 || confine_drop_caps() < 0) {
            fprintf(stderr, "usbhid: confining: %s\n", strerror(errno));
            return fail();
        }
        if (confine_syscalls(allowed_bus, (int)(sizeof allowed_bus / sizeof allowed_bus[0])) < 0) {
            fprintf(stderr, "usbhid: seccomp: %s\n", strerror(errno));
            return fail();
        }
    }
    struct usbhc *x = usbfs_open(root, ops, &why);
    if (!x) {
        fprintf(stderr, "usbhid: usbfs: %s\n", why);
        return fail();
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    printf("usbhid: %s: running (usbfs)\n", root ? root : "/dev/bus/usb");
    int r = serve(x, 0);
    usbhc_stop(x);
    return r ? fail() : 0;
}

#define USB_FDS 32                      /* (usbfs: one per device) */

/* the main loop: the controller (or usbfs's devices), the disks' and the
   network adapters' requests; polled: the controller has no descriptor
   to wait on, so come back within a few ms. Nonzero: it died. */
static int serve(struct usbhc *x, int polled)
{
    while (!stop) {
        struct pollfd p[USB_FDS + STORAGE_MAX + ETHER_MAX + ACM_MAX + UVC_MAX + ALSA_MAX];
        int n = usbhc_fds(x, p, USB_FDS);
        int disks = n;
        n += storage_fds(p + n, STORAGE_MAX);
        int nics = n;
        n += ether_fds(p + n, ETHER_MAX);
        int ttys = n;
        n += acm_fds(p + n, ACM_MAX);
        int cams = n;
        n += uvc_fds(p + n, UVC_MAX);
        int snds = n;
        n += alsa_fds(p + n, ALSA_MAX);
        poll(p, (nfds_t)n, polled ? 5 : 100);
        if (usbhc_run(x, 0) < 0)
            return 1;
        for (int i = disks; i < nics; i++)
            if (p[i].revents)
                storage_serve(p[i].fd);
        for (int i = nics; i < ttys; i++)
            if (p[i].revents)
                ether_serve(p[i].fd);
        for (int i = ttys; i < cams; i++)
            if (p[i].revents)
                acm_serve(p[i].fd);
        for (int i = cams; i < snds; i++)
            if (p[i].revents)
                uvc_serve(p[i].fd);
        for (int i = snds; i < n; i++)
            if (p[i].revents)
                alsa_serve(p[i].fd);
        storage_tick();
    }
    return 0;
}

static int fail(void)
{
    if (wait_mode)
        sleep(5);                       /* (init respawns us: not too fast) */
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    const char *why = "", *user = 0;
    int bus = 0;
    for (; argc > 1 && argv[1][0] == '-'; argc--, argv++)
        if (!strcmp(argv[1], "-b"))
            bus = 1;
        else if (!strcmp(argv[1], "-v"))
            verbose = 1;
        else if (!strcmp(argv[1], "-w"))
            wait_mode = 1;
        else if (!strcmp(argv[1], "-u") && argc > 2)
            user = argv[2], argc--, argv++;
        else if (!strcmp(argv[1], "-c") && argc > 2) {
            if ((classes = parse_classes(argv[2])) <= 0) {
                fprintf(stderr, "usbhid: -c %s: classes are hid, storage, net, serial, video, sound\n", argv[2]);
                return 2;
            }
            argc--, argv++;
        }
    if ((classes & (C_STORAGE | C_NET)) && nbdkeeper_start() < 0)   /* (first, while root, holding nothing yet) */
        fprintf(stderr, "usbhid: no helper for disks: %s\n", strerror(errno));
    static const struct usb_ops ops = { attach, report, detach };
    if (bus)
        return run_usbfs(&ops, argc > 1 ? argv[1] : 0);
    struct vfiodev *d = argc > 1 ? vfiodev_open(argv[1], 0, &why) : find_usb(&why, wait_mode);
    if (!d) {
        if (wait_mode && errno == ENODEV)
            for (;;)
                pause();                /* nothing to drive on this machine */
        fprintf(stderr, "usbhid: no device: %s: %s\n", why, strerror(errno));
        return fail();
    }
    struct usbhc *x = usbhc_open(d, &ops, &why);
    if (!x) {
        fprintf(stderr, "usbhid: %s: the controller: %s\n", vfiodev_name(d), why);
        return fail();
    }
    if (user && drop(d, user) < 0) {
        usbhc_stop(x);
        vfiodev_close(d);
        return fail();
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    printf("usbhid: %s: running (%s, %s, %s%s%s)\n", vfiodev_name(d), usbhc_kind(x), usbhc_fd(x) >= 0 ? "interrupts" : "polled", vfiodev_iommu(d) ? "IOMMU" : "no IOMMU",
           user ? ", as " : "", user ? user : "");
    int r = serve(x, usbhc_fd(x) < 0);
    usbhc_stop(x);
    vfiodev_close(d);
    return r ? fail() : 0;
}
