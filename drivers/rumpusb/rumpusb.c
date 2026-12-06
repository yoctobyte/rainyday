/* rumpusb: a USB host controller (xHCI, EHCI, OHCI, UHCI) driven by
   NetBSD's own USB stack, in a rump kernel, as a process over the device
   gate (ticket 0080). The first step: the controller attaches, its root hub
   and what is plugged in are found, and NetBSD's autoconfiguration says so
   (a device with no NetBSD driver in this kernel: "... not configured").
   Later steps serve the devices to programs (libusb; ticket 0080).
     rumpusb [-v] [-s SECONDS] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first USB controller there
   (PCI class 0c03). -v: NetBSD's autoconfiguration messages in full.
   -s: an MSi2500 SDR found streams for so many seconds, each reported
   (rdusb.c, the NetBSD side: every device nothing else takes is rdusb's,
   its descriptors said).
   The host side (the rump kernel's memory, the PCI hypercalls) is
   lib/rumphost.c, as rumpnic's. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <execinfo.h>
#include <time.h>
#include <rump/rump.h>
#include "../lib/vfiodev.h"
#include "../lib/rumphost.h"

static int verbose;
extern int rumpns_rdusb_stream_seconds;     /* (rdusb.c, in the rump kernel) */

/* the first USB host controller in /dev/vfio that we can have */
static struct vfiodev *find_hc(const char **why)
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
                fprintf(stderr, "rumpusb: %s: %s: %s\n", path, w, strerror(errno));
            continue;
        }
        if (vfiodev_cfg_read32(d, 0x08) >> 16 != 0x0c03) {  /* (class: serial bus, USB) */
            vfiodev_close(d);
            d = 0;
        }
    }
    if (dir)
        closedir(dir);
    errno = d ? 0 : ENODEV;
    return d;
}

static void crashed(int sig)
{
    void *pc[32];
    int n = backtrace(pc, 32);
    char line[64];
    int k = snprintf(line, sizeof line, "rumpusb: signal %d at:", sig);
    (void)!write(2, line, (size_t)k);
    for (int i = 0; i < n; i++) {
        k = snprintf(line, sizeof line, " %p", pc[i]);
        (void)!write(2, line, (size_t)k);
    }
    (void)!write(2, "\n", 1);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    rumphost_who = "rumpusb";
    signal(SIGSEGV, crashed);
    signal(SIGBUS, crashed);
    for (int c; (c = getopt(argc, argv, "vs:")) != -1;)
        switch (c) {
        case 'v': verbose = 1; break;
        case 's': rumpns_rdusb_stream_seconds = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: rumpusb [-v] [-s SECONDS] [GROUP]\n");
            return 2;
        }
    const char *why = "";
    struct vfiodev *d = optind < argc ? vfiodev_open(argv[optind], 0, &why) : find_hc(&why);
    if (!d) {
        fprintf(stderr, "rumpusb: %s: %s\n", why, strerror(errno));
        return 1;
    }
    rumphost_gate = d;
    uint32_t id = vfiodev_cfg_read32(d, 0);
    if (vfiodev_irq_single(d) < 0) {
        fprintf(stderr, "rumpusb: %s has neither MSI nor its interrupt pin\n", vfiodev_name(d));
        return 1;
    }
    vfiodev_bus_master(d, 1);
    if (!getenv("RUMP_MEMLIMIT"))
        setenv("RUMP_MEMLIMIT", "40m", 1);
    if (!getenv("RUMP_VERBOSE"))
        setenv("RUMP_VERBOSE", "1", 1);     /* (the attach messages: what was found) */
    if (!getenv("RUMP_NCPU"))
        setenv("RUMP_NCPU", "1", 1);
    printf("rumpusb: %04x:%04x at %s\n", id & 0xFFFF, id >> 16, vfiodev_name(d));
    int e = rump_init();
    if (e) {
        fprintf(stderr, "rumpusb: rump_init: %d\n", e);
        return 1;
    }
    printf("rumpusb: up\n");
    for (;;)
        pause();
}
