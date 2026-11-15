/* usbhid: a userland driver for USB keyboards, mice, tablets and storage on
   an xHCI, EHCI, OHCI or UHCI controller given to the device gate (vfio-pci.ids=...). Each HID
   interface becomes an input device through /dev/uinput, named as the
   device names itself; each USB disk a block device, /dev/nbdN (storage.c,
   through a small helper that keeps the right to make them: nbdkeeper).
   Runs on Gibux and on Linux.

   usbhid [-v] [-w] [-u USER] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first USB controller
   (xHCI, class 0c0330; EHCI, 0c0320; OHCI, 0c0310; UHCI, 0c0300) in /dev/vfio that nobody else
   holds: one usbhid per controller, each started the same way.
   -u USER (a name in /etc/passwd, or UID[:GID]): once the controller is
   ours, run as that user, with no new privileges, under a seccomp filter
   that allows only what driving it takes.
   -v: the HID fields found, and each report. -w: run under init's
   respawn: with no controller, wait for ever instead of exiting (and
   after a failure, wait 5 s before exiting).
   SIGTERM or SIGINT: stop the controller, remove the devices, exit. */
#define _GNU_SOURCE
#include "../lib/uinputdev.h"
#include "../lib/vfiodev.h"
#include "../lib/nbdkeeper.h"
#include "hid.h"
#include "storage.h"
#include "../lib/usb.h"
#include <dirent.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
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
static void on_signal(int s) { (void)s; stop = 1; }

static void emit(void *arg, int type, int code, int value) { uinputdev_event(arg, type, code, value); }

static void attach(struct usbhc *x, struct usbdev *u)
{
    (void)x;
    storage_attach(u);                  /* (its storage interface, if any; HID ones below) */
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
            ifd = p[5] == 3 ? p : 0;    /* class HID */
            report_len = 0;
        } else if (p[1] == 0x21 && ifd && p[0] >= 9) {
            report_len = p[7] | p[8] << 8;
        } else if (p[1] == 5 && ifd && report_len && (p[2] & 0x80) && (p[3] & 3) == 3 && v->n < MAX_IFACES) {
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
static struct vfiodev *find_usb(const char **why)
{
    DIR *dir = opendir("/dev/vfio");
    struct dirent *e;
    struct vfiodev *d = 0;
    *why = "no USB controller in /dev/vfio";
    while (dir && !d && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "vfio"))
            continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/vfio/%s", e->d_name);
        const char *w;
        if (!(d = vfiodev_open(path, 0, &w))) {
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

static int wait_mode;

/* USER: a name in /etc/passwd, or UID[:GID]; -1 if neither */
static int user_ids(const char *user, uid_t *uid, gid_t *gid)
{
    char *end;
    unsigned long u = strtoul(user, &end, 10);
    if (end != user && (!*end || *end == ':')) {
        *uid = (uid_t)u;
        *gid = *end ? (gid_t)strtoul(end + 1, 0, 10) : (gid_t)u;
        return 0;
    }
    FILE *f = fopen("/etc/passwd", "r");
    char line[512];
    size_t n = strlen(user);
    int r = -1;
    while (f && r < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, user, n) && line[n] == ':') {   /* name:x:uid:gid:... */
            char *p = strchr(line + n + 1, ':');
            if (p) {
                *uid = (uid_t)strtoul(p + 1, &p, 10);
                if (*p == ':') {
                    *gid = (gid_t)strtoul(p + 1, 0, 10);
                    r = 0;
                }
            }
        }
    if (f)
        fclose(f);
    return r;
}

/* the system calls driving the controller takes; anything else fails with EPERM */
static int confine(void)
{
#ifdef __x86_64__
    static const int allowed[] = {
        SYS_read, SYS_write, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64, SYS_ioctl, SYS_poll,
        SYS_ppoll, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex,
        SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_restart_syscall, SYS_pause,
        SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime, SYS_getpid, SYS_gettid, SYS_tgkill,
        SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
        SYS_socketpair, SYS_sendmsg, SYS_recvfrom,     /* (storage: a disk's socket, handed to nbdkeeper) */
    };
    enum { N = sizeof allowed / sizeof allowed[0] };
    struct sock_filter f[N + 5];
    int k = 0;
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < N; i++)         /* the nth: on a match, jump to the ALLOW at the end */
        f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)allowed[i], (unsigned char)(N - i), 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
    struct sock_filter allow = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_filter all[N + 6];
    memcpy(all, f, sizeof f[0] * (size_t)k);
    all[k++] = allow;
    struct sock_fprog prog = { (unsigned short)k, all };
    return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) < 0 ? -1 : 0;
#else
    errno = ENOSYS;
    return -1;                          /* (the list above is x86-64's) */
#endif
}

/* give up root: the DMA memory and uinput handles it will need taken
   first, then the user's ids, no new privileges, the filter */
static int drop(struct vfiodev *d, const char *user)
{
    uid_t uid;
    gid_t gid;
    if (user_ids(user, &uid, &gid) < 0) {
        fprintf(stderr, "usbhid: no user %s\n", user);
        return -1;
    }
    if (vfiodev_dma_reserve(d, 4u << 20) < 0 || uinputdev_preopen(8) < 0) {
        fprintf(stderr, "usbhid: DMA memory or /dev/uinput: %s\n", strerror(errno));
        return -1;
    }
    if (setgroups(0, 0) < 0 || setgid(gid) < 0 || setuid(uid) < 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
        fprintf(stderr, "usbhid: becoming %s: %s\n", user, strerror(errno));
        return -1;
    }
    if (confine() < 0) {
        fprintf(stderr, "usbhid: seccomp: %s\n", strerror(errno));
        return -1;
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
    for (; argc > 1 && argv[1][0] == '-'; argc--, argv++)
        if (!strcmp(argv[1], "-v"))
            verbose = 1;
        else if (!strcmp(argv[1], "-w"))
            wait_mode = 1;
        else if (!strcmp(argv[1], "-u") && argc > 2)
            user = argv[2], argc--, argv++;
    if (nbdkeeper_start() < 0)          /* (first, while root, holding nothing yet) */
        fprintf(stderr, "usbhid: no helper for disks: %s\n", strerror(errno));
    struct vfiodev *d = argc > 1 ? vfiodev_open(argv[1], 0, &why) : find_usb(&why);
    if (!d) {
        if (wait_mode && errno == ENODEV)
            for (;;)
                pause();                /* nothing to drive on this machine */
        fprintf(stderr, "usbhid: no device: %s: %s\n", why, strerror(errno));
        return fail();
    }
    static const struct usb_ops ops = { attach, report, detach };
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
    int r = 0;
    while (!stop) {
        struct pollfd p[1 + STORAGE_MAX];
        int n = 0, xfd = usbhc_fd(x);
        if (xfd >= 0) {
            p[0].fd = xfd;
            p[0].events = POLLIN;
            p[0].revents = 0;
            n = 1;
        }
        int disks = n;
        n += storage_fds(p + n, STORAGE_MAX);
        poll(p, (nfds_t)n, xfd >= 0 ? 100 : 5);
        if (usbhc_run(x, 0) < 0) {
            r = 1;
            break;
        }
        for (int i = disks; i < n; i++)
            if (p[i].revents)
                storage_serve(p[i].fd);
        storage_tick();
    }
    usbhc_stop(x);
    vfiodev_close(d);
    return r ? fail() : 0;
}
