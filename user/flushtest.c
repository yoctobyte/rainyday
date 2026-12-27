/* flushtest: what is written goes to the disk by itself, without a sync
   (bdflush: dirty 30 s, looked at every 5 s). units.sh's ext4 image
   (/dtfs.img) copied into a tmpfs file, a loop device on it, mounted; a
   file with a marker written and a directory made, nothing synced; the
   tmpfs file itself (what the "disk" holds) searched for both: there
   within 50 s. Then a shared mapping's writes, never msynced: within 80 s,
   twice to the same page; and the same through an overlay on it (the pages
   are the upper file's, the mapping the overlay's). Before bdflush nothing reached the disk but at sync,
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
#include <sys/wait.h>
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
static const char mmark1[] = "rainyday-flushtest-mapped-one-b81d";
static const char mmark2[] = "rainyday-flushtest-mapped-two-44ac";

static int on_disk(const char *img, const char *what);

/* every second up to limit s: what is on the disk yet */
static int wait_disk(const char *img, const char *what, int limit)
{
    for (int t = 0; t < limit; t++) {
        if (on_disk(img, what) == 1)
            return t;
        sleep(1);
    }
    return -1;
}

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
    /* the file to map, made and synced first (an fsync may write more
       than its own file: before the rest is written) */
    static const char mmark3[] = "rainyday-flushtest-cut-short-90e1";
    static const char mmark4[] = "rainyday-flushtest-child-gone-3c7d";
    int mf = open("/tmp/ftm/m", O_RDWR | O_CREAT | O_TRUNC, 0644);
    memset(b, 'm', 3 * 4096);
    int mok = mf >= 0 && write(mf, b, 3 * 4096) == 3 * 4096 && fsync(mf) == 0;
    char *m = mok ? mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 0) : MAP_FAILED;
    check("a file mapped shared", m != MAP_FAILED);
    static const char mmark5[] = "rainyday-flushtest-overlay-one-5e02";
    static const char mmark6[] = "rainyday-flushtest-overlay-two-d94b";
    mkdir("/tmp/fto", 0755);
    mkdir("/tmp/ftm/l", 0755), mkdir("/tmp/ftm/u", 0755), mkdir("/tmp/ftm/w", 0755);
    int ov = mount("overlay", "/tmp/fto", "overlay", 0, "lowerdir=/tmp/ftm/l,upperdir=/tmp/ftm/u,workdir=/tmp/ftm/w") == 0;
    int of = -1;
    char *om = MAP_FAILED;
    if (ov) {
        of = open("/tmp/fto/m", O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (of >= 0 && write(of, b, 4096) == 4096 && fsync(of) == 0)
            om = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, of, 0);
        check("a file on an overlay mapped shared", om != MAP_FAILED);
    } else {
        printf("flushtest: (no overlay here: errno %d)\n", errno);
    }
    /* all at once, none synced (one flush period for all of them, not
       one each): a file's data; a directory; a shared mapping's write
       (read first: mapped read-only, the write faults to be known); a
       page written, then its part of the region cut short (nothing
       written then); a page written by a process that exits (its page
       tables freed before its regions) */
    int fd = open("/tmp/ftm/f", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    for (int i = 0; i < 64; i++)
        memcpy(b + i * 64, marker, sizeof marker - 1);
    check("a file written (no sync)", fd >= 0 && write(fd, b, 4096) == 4096);
    close(fd);
    char p[64];
    snprintf(p, sizeof p, "/tmp/ftm/%s", dname);
    check("a directory made (no sync)", mkdir(p, 0755) == 0);
    if (m != MAP_FAILED) {
        volatile char c = m[4096];
        (void)c;
        memcpy(m + 4096 + 100, mmark1, sizeof mmark1 - 1);
        memcpy(m + 2 * 4096 + 300, mmark3, sizeof mmark3 - 1);
        munmap(m + 2 * 4096, 4096);
        pid_t kid = fork();
        if (kid == 0) {
            char *cm = mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 0);
            if (cm != MAP_FAILED)
                memcpy(cm + 400, mmark4, sizeof mmark4 - 1);
            _exit(0);
        }
        int st = 0;
        waitpid(kid, &st, 0);
    }
    if (om != MAP_FAILED)
        memcpy(om + 100, mmark5, sizeof mmark5 - 1);
    sleep(8);
    printf("flushtest: (after 8 s: the data %s, the directory %s on the disk)\n",
           on_disk("/tmp/ft/disk", marker) ? "already" : "not yet", on_disk("/tmp/ft/disk", dname) ? "already" : "not yet");
    int data = 0, dir = 0, m1 = 0, m3 = 0, m4 = 0, m5 = om == MAP_FAILED, at = 0;
    for (at = 8; at < 80 && !(data && dir && m1 && m3 && m4 && m5); at++) {
        sleep(1);
        data = on_disk("/tmp/ft/disk", marker) == 1;
        dir = on_disk("/tmp/ft/disk", dname) == 1;
        m1 = on_disk("/tmp/ft/disk", mmark1) == 1;
        m3 = on_disk("/tmp/ft/disk", mmark3) == 1;
        m4 = on_disk("/tmp/ft/disk", mmark4) == 1;
        m5 = om == MAP_FAILED || on_disk("/tmp/ft/disk", mmark5) == 1;
    }
    printf("flushtest: (on the disk after %d s)\n", at);
    check("the file's data on the disk by itself, within 80 s", data);
    check("the directory's entry on the disk by itself, within 80 s", dir);
    check("a shared mapping's write on the disk by itself (no msync)", m1);
    check("a page written, then unmapped (the region cut short): on the disk by itself", m3);
    check("a page written by a process that exited: on the disk by itself", m4);
    if (om != MAP_FAILED) {
        check("a mapping's write through the overlay on the disk by itself", m5);
        memcpy(om + 200, mmark6, sizeof mmark6 - 1);    /* (the second write, as below) */
    }
    if (m != MAP_FAILED) {
        /* a second write to the same page after the first went: the page
           write-protected again, its next write marked anew */
        memcpy(m + 4096 + 200, mmark2, sizeof mmark2 - 1);
        int t2 = wait_disk("/tmp/ft/disk", mmark2, 80);
        printf("flushtest: (its second write, to the same page, after %d s)\n", t2);
        check("the same page written again after that: on the disk too", t2 >= 0);
        check("the mapping reads what it wrote", !memcmp(m + 4096 + 100, mmark1, sizeof mmark1 - 1) &&
                                                 !memcmp(m + 4096 + 200, mmark2, sizeof mmark2 - 1) && m[0] == 'm');
        if (om != MAP_FAILED)
            check("the overlay's page written again: on the disk too", wait_disk("/tmp/ft/disk", mmark6, 40) >= 0);
        munmap(m, 2 * 4096);
    }
    if (om != MAP_FAILED)
        munmap(om, 4096);
    if (of >= 0)
        close(of);
    if (ov)
        check("the overlay unmounted", umount("/tmp/fto") == 0);
    if (mf >= 0)
        close(mf);
    check("umount", umount("/tmp/ftm") == 0);
    ioctl(lf, LOOP_CLR_FD, 0);
    close(lf);
    umount("/tmp/ft");
    printf("flushtest: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
