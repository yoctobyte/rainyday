/* flushtest: what is written goes to the disk by itself, without a sync
   (bdflush: dirty 30 s, looked at every 5 s). units.sh's ext4 image
   (/dtfs.img) copied into a tmpfs file, a loop device on it, mounted; a
   file with a marker written and a directory made, nothing synced; the
   tmpfs file itself (what the "disk" holds) searched for both: there
   within 45 s. Before bdflush nothing reached the disk but at sync,
   fsync or umount, so a power cut took everything since. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MB (1UL << 20)

static int fails;

static void check(const char *what, int ok)
{
    printf("flushtest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static const char marker[] = "rainyday-flushtest-marker-7f3a91";
static const char dname[] = "flushtest-dir-e5c2";

/* is it in the disk's file (read past any cache of the loop device) */
static int on_disk(const char *img, const char *what)
{
    int fd = open(img, O_RDONLY);
    if (fd < 0)
        return -1;
    static char b[16 * MB + 64];
    ssize_t n = read(fd, b, 16 * MB);
    close(fd);
    if (n <= 0)
        return -1;
    return memmem(b, (size_t)n, what, strlen(what)) != 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    mkdir("/tmp/ft", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/ft", "tmpfs", 0, "size=40m") == 0);
    int in = open("/dtfs.img", O_RDONLY), out = open("/tmp/ft/disk", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    static char b[MB];
    ssize_t k;
    int ok = in >= 0 && out >= 0;
    while (ok && (k = read(in, b, sizeof b)) > 0)
        ok = write(out, b, (size_t)k) == k;
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    check("units.sh's ext4 image copied", ok);
    int ctl = open("/dev/loop-control", O_RDWR), n = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/loop%d", n);
    int lf = n >= 0 ? open(dev, O_RDWR) : -1, bf = open("/tmp/ft/disk", O_RDWR);
    check("a loop device on it", lf >= 0 && bf >= 0 && ioctl(lf, LOOP_SET_FD, bf) == 0);
    close(bf);
    mkdir("/tmp/ftm", 0755);
    check("mounted", mount(dev, "/tmp/ftm", "ext4", 0, 0) == 0);
    check("not there before", on_disk("/tmp/ft/disk", marker) == 0 && on_disk("/tmp/ft/disk", dname) == 0);
    int fd = open("/tmp/ftm/f", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    for (int i = 0; i < 64; i++)
        memcpy(b + i * 64, marker, sizeof marker - 1);
    check("a file written (no sync)", fd >= 0 && write(fd, b, 4096) == 4096);
    close(fd);
    char p[64];
    snprintf(p, sizeof p, "/tmp/ftm/%s", dname);
    check("a directory made (no sync)", mkdir(p, 0755) == 0);
    sleep(8);
    printf("flushtest: (after 8 s: the data %s, the directory %s on the disk)\n",
           on_disk("/tmp/ft/disk", marker) ? "already" : "not yet", on_disk("/tmp/ft/disk", dname) ? "already" : "not yet");
    int data = 0, dir = 0, at = 0;
    for (at = 8; at < 50 && !(data && dir); at++) {
        sleep(1);
        data = on_disk("/tmp/ft/disk", marker) == 1;
        dir = on_disk("/tmp/ft/disk", dname) == 1;
    }
    printf("flushtest: (on the disk after %d s)\n", at);
    check("the file's data on the disk by itself, within 50 s", data);
    check("the directory's entry on the disk by itself, within 50 s", dir);
    check("umount", umount("/tmp/ftm") == 0);
    ioctl(lf, LOOP_CLR_FD, 0);
    close(lf);
    umount("/tmp/ft");
    printf("flushtest: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
