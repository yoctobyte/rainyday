/* usbdiscardtest: USBDEVFS_DISCARDURB ends that URB alone (ticket 0082).
   On QEMU's usb-tablet (0627:0001, route B: the kernel's usbfs over
   rumpusb): three interrupt-IN URBs wait for the tablet; the middle one
   discarded comes back -ENOENT, the other two still wait; then the
   tablet moves (tools/rumpusbtest.sh's QMP, after our "ready") and both
   come back with reports, in order. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <poll.h>

static int attr(const char *dev, const char *name, char *b, int n)
{
    char p[256];
    snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/%s", dev, name);
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    if (!fgets(b, n, f)) { fclose(f); return -1; }
    fclose(f);
    b[strcspn(b, "\n")] = 0;
    return 0;
}

/* (QEMU's keyboard is 0627:0001 too: the tablet's interface is a
   keyboard's (boot protocol 1) is not, by the descriptors its node reads) */
static int is_tablet(const char *node)
{
    unsigned char d[1024];
    int fd = open(node, O_RDONLY);
    if (fd < 0)
        return 0;
    int n = (int)read(fd, d, sizeof d);
    close(fd);
    for (int o = 0; o + 2 <= n && d[o] >= 2; o += d[o])
        if (d[o + 1] == 4 && o + 8 <= n)
            return d[o + 7] != 1;   /* (the keyboard: 1; QEMU's tablet: 0, not a boot mouse) */
    printf("usbdiscardtest: %s: %d bytes of descriptors, no interface\n", node, n);
    return 0;
}

static int reap(int fd, struct usbdevfs_urb **u, int wait_ms)
{
    if (wait_ms) {
        struct pollfd p = { fd, POLLOUT, 0 };
        if (poll(&p, 1, wait_ms) <= 0)
            return -ETIMEDOUT;
    }
    return ioctl(fd, USBDEVFS_REAPURBNDELAY, u) < 0 ? -errno : 0;
}

int main(int argc, char **argv)
{
    int nodiscard = argc > 1 && !strcmp(argv[1], "-n");     /* (a check of the test: no discard, the tablet must still answer) */
    setvbuf(stdout, 0, _IONBF, 0);
    DIR *dir = opendir("/sys/bus/usb/devices");
    struct dirent *de;
    char path[64] = "", v[32], p[32], bus[16], dn[16];
    while (dir && (de = readdir(dir)))
        if (attr(de->d_name, "idVendor", v, sizeof v) == 0 && attr(de->d_name, "idProduct", p, sizeof p) == 0 &&
            !strcmp(v, "0627") && !strcmp(p, "0001") && attr(de->d_name, "busnum", bus, sizeof bus) == 0 &&
            attr(de->d_name, "devnum", dn, sizeof dn) == 0) {
            char node[64];
            snprintf(node, sizeof node, "/dev/bus/usb/%03d/%03d", atoi(bus), atoi(dn));
            if (is_tablet(node))
                strcpy(path, node);
        }
    if (!*path) { printf("usbdiscardtest: FAIL no tablet\n"); return 1; }
    int fd = open(path, O_RDWR);
    unsigned ifno = 0, cfg = 1;
    if (fd >= 0)
        (void)ioctl(fd, USBDEVFS_SETCONFIGURATION, &cfg);   /* (configured: else its endpoint is not there) */
    if (fd < 0 || ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifno) < 0) {
        printf("usbdiscardtest: FAIL open/claim %s: %s\n", path, strerror(errno));
        return 1;
    }
    /* as usbhid: SET_IDLE (reports on changes only), SET_PROTOCOL report */
    struct usbdevfs_ctrltransfer ct = { 0x21, 0x0A, 0, 0, 0, 1000, 0 };
    (void)ioctl(fd, USBDEVFS_CONTROL, &ct);
    ct.bRequest = 0x0B;
    ct.wValue = 1;
    (void)ioctl(fd, USBDEVFS_CONTROL, &ct);
    static unsigned char buf[3][64];
    struct usbdevfs_urb urb[3];
    for (int i = 0; i < 3; i++) {
        memset(&urb[i], 0, sizeof urb[i]);
        urb[i].type = USBDEVFS_URB_TYPE_INTERRUPT;
        urb[i].endpoint = 0x81;
        urb[i].buffer = buf[i];
        urb[i].buffer_length = sizeof buf[i];
        urb[i].usercontext = (void *)(long)(i + 1);
        if (ioctl(fd, USBDEVFS_SUBMITURB, &urb[i]) < 0) {
            printf("usbdiscardtest: FAIL submit %d: %s\n", i, strerror(errno));
            return 1;
        }
    }
    int fails = 0, q[3] = { 0, 1, 2 };     /* (their order on the endpoint) */
    struct usbdevfs_urb *u = 0;
    /* (anything already there: the tablet's first report, reaped and sent again) */
    while (reap(fd, &u, 300) == 0) {
        if (u->status == 0 && ioctl(fd, USBDEVFS_SUBMITURB, u) == 0) {
            int k = (int)(u - urb), j = 0;
            while (q[j] != k) j++;
            for (; j < 2; j++) q[j] = q[j + 1];
            q[2] = k;
            continue;
        }
        printf("usbdiscardtest: FAIL an early end: urb %ld status %d\n", (long)u->usercontext, u->status);
        fails++;
    }
    if (nodiscard) {
        printf("usbdiscardtest: ready\n");
        for (int n = 0; n < 3; n++) {
            int r = reap(fd, &u, 10000);
            printf("usbdiscardtest: -n: r %d urb %ld status %d len %d\n", r, r ? 0L : (long)u->usercontext,
                   r ? 0 : u->status, r ? 0 : u->actual_length);
        }
        return 0;
    }
    if (ioctl(fd, USBDEVFS_DISCARDURB, &urb[1]) < 0) {
        printf("usbdiscardtest: FAIL discard: %s\n", strerror(errno));
        return 1;
    }
    int r = reap(fd, &u, 2000);
    if (r || u != &urb[1] || u->status != -ENOENT) {
        printf("usbdiscardtest: FAIL the discarded one: r %d urb %ld status %d\n", r, r ? 0L : (long)u->usercontext,
               r ? 0 : u->status);
        fails++;
    }
    r = reap(fd, &u, 500);
    if (r != -ETIMEDOUT) {
        printf("usbdiscardtest: FAIL another ended with it: r %d urb %ld status %d\n", r, r ? 0L : (long)u->usercontext,
               r ? 0 : u->status);
        fails++;
    }
    printf("usbdiscardtest: ready\n");     /* (the tablet moves now) */
    int left[2], nl = 0;
    for (int j = 0; j < 3; j++)
        if (q[j] != 1)
            left[nl++] = q[j];
    for (int n = 0; n < 2; n++) {
        r = reap(fd, &u, 10000);
        if (r || u->status != 0 || u->actual_length <= 0 || (u != &urb[0] && u != &urb[2])) {
            printf("usbdiscardtest: FAIL a waiting one: r %d urb %ld status %d len %d\n", r,
                   r ? 0L : (long)u->usercontext, r ? 0 : u->status, r ? 0 : u->actual_length);
            fails++;
            break;
        }
        if (u != &urb[left[n]]) {
            printf("usbdiscardtest: FAIL out of order: urb %ld where %d was next\n", (long)u->usercontext, left[n] + 1);
            fails++;
        }
    }
    if (fails)
        return 1;
    printf("usbdiscardtest: ok\n");
    return 0;
}
