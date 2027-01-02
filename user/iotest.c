/* cgroup v2's io controller: io.max holds a cgroup's reads and writes of a
   disk to its rates (bytes and operations a second, a tenth of a second of
   them at once), io.stat counts them. A loop device on a tmpfs file is the
   disk; O_DIRECT so that every read reaches it.
   Also on Linux (as root, with cgroup2 at /sys/fs/cgroup or mountable). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CG "/tmp/iocg"
#define MB (1024 * 1024)

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("iotest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static int put(const char *file, const char *s)
{
    int fd = open(file, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

static const char *get(const char *file)
{
    static char b[1024];
    int fd = open(file, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    close(fd);
    b[n < 0 ? 0 : n] = 0;
    return b;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* a child in cgroup cg reads (or writes) n blocks of bs at dev, O_DIRECT;
   the seconds it took, <0 on an error */
static double xfer(const char *cg, const char *dev, int write, int n, int bs)
{
    int pfd[2];
    if (pipe(pfd))
        return -1;
    double t0 = now();
    pid_t c = fork();
    if (c == 0) {
        char f[128];
        snprintf(f, sizeof f, CG "/%s/cgroup.procs", cg);
        if (put(f, "0"))
            _exit(9);
        int fd = open(dev, (write ? O_WRONLY : O_RDONLY) | O_DIRECT);
        void *b;
        if (fd < 0 || posix_memalign(&b, 4096, bs))
            _exit(8);
        memset(b, 0x5a, bs);
        for (int i = 0; i < n; i++)
            if ((write ? pwrite(fd, b, bs, (off_t)i * bs) : pread(fd, b, bs, (off_t)i * bs)) != bs)
                _exit(7);
        _exit(0);
    }
    close(pfd[0]), close(pfd[1]);
    int st = 1;
    while (waitpid(c, &st, WNOHANG) == 0) {
        if (now() - t0 > 60) {          /* (not to be killed: it waits in the transfer) */
            printf("iotest: FAIL a transfer of %s's stands still\n", cg);
            exit(1);
        }
        usleep(2000);
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? now() - t0 : -WEXITSTATUS(st);
}

static unsigned long long stat_of(const char *cg, const char *key, const char *majmin)
{
    char f[128];
    snprintf(f, sizeof f, CG "/%s/io.stat", cg);
    const char *s = get(f), *l = strstr(s, majmin);
    const char *k = l ? strstr(l, key) : 0;
    return k ? strtoull(k + strlen(key), 0, 10) : 0;
}

int main(void)
{
    if (geteuid() != 0) {
        printf("iotest: not root, skipped\niotest: ok\n");
        return 0;
    }
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0) && errno != EBUSY) {
        printf("iotest: no cgroup2 (%d), skipped\niotest: ok\n", errno);
        return 0;
    }
    if (!strstr(get(CG "/cgroup.controllers"), "io")) {
        printf("iotest: FAIL no io controller: %s\n", get(CG "/cgroup.controllers"));
        return 1;
    }
    CHECK(put(CG "/cgroup.subtree_control", "+io") == 0, "+io");
    rmdir(CG "/lim"), rmdir(CG "/free");
    CHECK(mkdir(CG "/lim", 0755) == 0 && mkdir(CG "/free", 0755) == 0, "mkdir");
    CHECK(access(CG "/lim/io.max", F_OK) == 0 && access(CG "/lim/io.stat", F_OK) == 0, "io.max and io.stat there");

    /* the disk: a loop device on an 8 MiB tmpfs file */
    mkdir("/tmp/iotmp", 0755);
    mount("tmpfs", "/tmp/iotmp", "tmpfs", 0, "size=16m");
    int ffd = open("/tmp/iotmp/img", O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(ffd >= 0 && ftruncate(ffd, 8 * MB) == 0, "backing file");
    int ctl = open("/dev/loop-control", O_RDWR), nr = ctl < 0 ? -1 : ioctl(ctl, LOOP_CTL_GET_FREE);
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/loop%d", nr);
    int lfd = open(dev, O_RDWR);
    CHECK(nr >= 0 && lfd >= 0 && ioctl(lfd, LOOP_SET_FD, ffd) == 0, "loop %s", dev);
    struct stat st;
    fstat(lfd, &st);
    char mm[32], w[128];
    snprintf(mm, sizeof mm, "%u:%u ", major(st.st_rdev), minor(st.st_rdev));

    /* refused: an unknown key, no device, a zero rate */
    snprintf(w, sizeof w, "%sfoo=1", mm);
    CHECK(put(CG "/lim/io.max", w) < 0 && errno == EINVAL, "unknown key refused");
    snprintf(w, sizeof w, "%srbps=0", mm);
    CHECK(put(CG "/lim/io.max", w) < 0 && errno == EINVAL, "rbps=0 refused");
    CHECK(put(CG "/lim/io.max", "250:250 rbps=1000") < 0 && errno == ENODEV, "no such disk refused");

    double tf = xfer("free", dev, 0, 32, 128 * 1024);
    snprintf(w, sizeof w, "%srbps=2097152 wiops=100", mm);
    CHECK(put(CG "/lim/io.max", w) == 0, "io.max set: %s", w);
    const char *m = get(CG "/lim/io.max");
    CHECK(strstr(m, "rbps=2097152 wbps=max riops=max wiops=100"), "io.max reads back: %s", m);
    double tr = xfer("lim", dev, 0, 32, 128 * 1024);                /* 4 MiB at 2 MiB/s */
    double tw = xfer("lim", dev, 1, 50, 4096);                      /* 50 writes at 100 a second */
    double tw2 = xfer("free", dev, 1, 50, 4096);
    printf("iotest: 4 MiB read: %.2f s free, %.2f s under rbps 2 MiB; 50 writes: %.2f s under wiops 100, %.2f s free\n",
           tf, tr, tw, tw2);
    CHECK(tf >= 0 && (tf < 1.0 || tf < tr / 2), "unlimited read quick (%.2f s, limited %.2f s)", tf, tr);
    CHECK(tr >= 1.7 && tr < 3.0, "read held to 2 MiB/s: %.2f s", tr);
    CHECK(tw >= 0.35 && tw < 1.5, "writes held to 100/s: %.2f s", tw);
    CHECK(tw2 >= 0 && tw2 < 0.3, "unlimited writes quick");
    unsigned long long rb = stat_of("lim", "rbytes=", mm), wio = stat_of("lim", "wios=", mm);
    printf("iotest: io.stat: %s", get(CG "/lim/io.stat"));
    CHECK(rb >= 4ULL * MB, "io.stat rbytes %llu", rb);
    CHECK(wio >= 50, "io.stat wios %llu", wio);
    CHECK(stat_of("free", "rbytes=", mm) >= 4ULL * MB, "the other cgroup counted apart");

    /* many short waits, a little over the millisecond that is let through: the
       kernel read its clock twice, and a CPU held up for some 11 ms in
       between (a busy host's) would have slept for ever */
    snprintf(w, sizeof w, "%swiops=900", mm);
    CHECK(put(CG "/lim/io.max", w) == 0, "wiops=900");
    double te = xfer("lim", dev, 1, 1500, 4096);
    CHECK(te >= 1.4 && te < 30, "1500 writes at 900/s: %.2f s", te);

    snprintf(w, sizeof w, "%srbps=max wiops=max", mm);
    CHECK(put(CG "/lim/io.max", w) == 0, "limits lifted");
    double t3 = xfer("lim", dev, 0, 32, 128 * 1024);
    CHECK(t3 >= 0 && t3 < 1.0, "read quick again: %.2f", t3);
    CHECK(!strstr(get(CG "/lim/io.max"), mm), "io.max empty again: %s", get(CG "/lim/io.max"));

    ioctl(lfd, LOOP_CLR_FD, 0);
    close(lfd), close(ffd);
    umount("/tmp/iotmp");
    rmdir(CG "/lim"), rmdir(CG "/free");
    CHECK(put(CG "/cgroup.subtree_control", "-io") == 0, "-io");
    printf(bad ? "iotest: FAIL\n" : "iotest: ok\n");
    return bad;
}
