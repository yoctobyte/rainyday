/* devhosttest: video and sound devices served by a process (/dev/dri-host's
   DRIHOST_REGISTER_KIND, dev/dri.c; ticket 0089: a USB camera's and sound
   card's class drivers). A forked server registers the lowest free video
   node and sound card and answers each open and ioctl with the node it
   came through (the request's minor). Checked: /dev/video0 is 81:0 and
   /dev/snd/controlC0, pcmC0D0p, pcmC0D0c are 116:0, 16, 24, mode 0660,
   groups video (27) and audio (18); a V4L2 QUERYCAP and an ALSA
   PVERSION are answered through them; a second registration gets the next
   number; a user may not register, but a server that gave up root may
   through DRIHOST_NEW of a file root opened; when the server goes, the
   nodes do. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <rainyday/drihost.h>

struct v4l2_capability {                /* Linux's include/uapi/linux/videodev2.h */
    uint8_t driver[16], card[32], bus_info[32];
    uint32_t version, capabilities, device_caps, reserved[3];
};
#define VIDIOC_QUERYCAP _IOR('V', 0, struct v4l2_capability)
#define SNDRV_CTL_IOCTL_PVERSION _IOR('U', 0x00, int)
#define SNDRV_PCM_IOCTL_PVERSION _IOR('A', 0x00, int)

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("devhosttest: FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static void reply(int h, uint64_t id, long result, const void *data, uint32_t size)
{
    char buf[sizeof(struct drihost_reply) + 256];
    struct drihost_reply r = { id, result, size, 0 };
    memcpy(buf, &r, sizeof r);
    if (size)
        memcpy(buf + sizeof r, data, size);
    if (write(h, buf, sizeof r + size) < 0)
        printf("devhosttest: FAIL: reply: %s\n", strerror(errno));
}

/* one server of a kind: answers until told to stop (an ioctl 'X') */
static int serve(uint32_t kind, int ready_fd)
{
    int h = open("/dev/dri-host", O_RDWR);
    struct drihost_register r = { kind, DRIHOST_ANY };
    long n = h < 0 ? -1 : ioctl(h, DRIHOST_REGISTER_KIND, &r);
    char c = (char)('0' + n);
    if (n < 0 || write(ready_fd, &c, 1) != 1) {
        printf("devhosttest: FAIL: register kind %u: %s\n", kind, strerror(errno));
        return 1;
    }
    char buf[4096];
    for (;;) {
        long k = read(h, buf, sizeof buf);
        if (k < (long)sizeof(struct drihost_req))
            return 2;
        struct drihost_req q;
        memcpy(&q, buf, sizeof q);
        if (q.op == DRIHOST_OPEN || q.op == DRIHOST_RELEASE) {
            if (q.op == DRIHOST_OPEN)
                reply(h, q.id, 0, 0, 0);
            continue;
        }
        if (q.op != DRIHOST_IOCTL) {
            reply(h, q.id, -EINVAL, 0, 0);
            continue;
        }
        if (q.cmd == VIDIOC_QUERYCAP) {
            struct v4l2_capability cap;
            memset(&cap, 0, sizeof cap);
            snprintf((char *)cap.driver, sizeof cap.driver, "devhosttest");
            snprintf((char *)cap.bus_info, sizeof cap.bus_info, "minor %u", q.minor);
            cap.capabilities = 0x84000001;       /* (VIDEO_CAPTURE | STREAMING | DEVICE_CAPS) */
            reply(h, q.id, 0, &cap, sizeof cap);
        } else if (q.cmd == SNDRV_CTL_IOCTL_PVERSION || q.cmd == SNDRV_PCM_IOCTL_PVERSION) {
            int v = (int)(0x20000 + q.minor);    /* (the minor, so the client sees which node) */
            reply(h, q.id, 0, &v, sizeof v);
        } else if (q.cmd == _IO('X', 0)) {
            reply(h, q.id, 0, 0, 0);
            return 0;
        } else {
            reply(h, q.id, -ENOTTY, 0, 0);
        }
    }
}

static void node(const char *path, unsigned major, unsigned minor, unsigned gid)
{
    struct stat st;
    CHECK(stat(path, &st) == 0, "%s: %s", path, strerror(errno));
    CHECK(S_ISCHR(st.st_mode) && major(st.st_rdev) == major && minor(st.st_rdev) == minor &&
          (st.st_mode & 0777) == 0660 && st.st_gid == gid,
          "%s: mode %o, %u:%u, gid %u (wanted 0660 %u:%u gid %u)", path, st.st_mode & 0777,
          major(st.st_rdev), minor(st.st_rdev), st.st_gid, major, minor, gid);
}

static pid_t start(uint32_t kind, int *num)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    pid_t s = fork();
    if (s == 0)
        _exit(serve(kind, p[1]));
    char c = 0;
    if (read(p[0], &c, 1) != 1)
        return -1;
    close(p[0]);
    close(p[1]);
    *num = c - '0';
    return s;
}

static void stop(const char *path, pid_t s)
{
    int fd = open(path, O_RDWR);
    ioctl(fd, _IO('X', 0));
    close(fd);
    int st;
    waitpid(s, &st, 0);
}

int main(void)
{
    int v0, v1, s0;
    pid_t vs = start(DRIHOST_KIND_VIDEO, &v0), vs2 = start(DRIHOST_KIND_VIDEO, &v1);
    pid_t ss = start(DRIHOST_KIND_SOUND, &s0);
    CHECK(vs > 0 && vs2 > 0 && ss > 0, "no servers");
    CHECK(v0 == 0 && v1 == 1 && s0 == 0, "numbers %d %d %d (wanted 0 1 0)", v0, v1, s0);

    node("/dev/video0", 81, 0, 27);
    node("/dev/video1", 81, 1, 27);
    node("/dev/snd/controlC0", 116, 0, 18);
    node("/dev/snd/pcmC0D0p", 116, 16, 18);
    node("/dev/snd/pcmC0D0c", 116, 24, 18);

    int fd = open("/dev/video1", O_RDWR);
    struct v4l2_capability cap;
    memset(&cap, 0, sizeof cap);
    CHECK(fd >= 0 && ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0, "QUERYCAP: %s", strerror(errno));
    CHECK(!strcmp((char *)cap.driver, "devhosttest") && !strcmp((char *)cap.bus_info, "minor 1") &&
          cap.capabilities == 0x84000001, "QUERYCAP gave [%s] [%s] %x", cap.driver, cap.bus_info, cap.capabilities);
    close(fd);

    static const struct { const char *p; int minor; unsigned long cmd; } snd[] = {
        { "/dev/snd/controlC0", 0, SNDRV_CTL_IOCTL_PVERSION },
        { "/dev/snd/pcmC0D0p", 16, SNDRV_PCM_IOCTL_PVERSION },
        { "/dev/snd/pcmC0D0c", 24, SNDRV_PCM_IOCTL_PVERSION } };
    for (int i = 0; i < 3; i++) {
        int v = 0;
        fd = open(snd[i].p, O_RDWR);
        CHECK(fd >= 0 && ioctl(fd, snd[i].cmd, &v) == 0 && v == 0x20000 + snd[i].minor,
              "%s: PVERSION %x (%s)", snd[i].p, v, strerror(errno));
        close(fd);
    }
    /* a minor the card never made */
    if (mknod("/dev/snd/bogus", S_IFCHR | 0600, makedev(116, 5)) == 0) {
        fd = open("/dev/snd/bogus", O_RDWR);
        CHECK(fd < 0 && errno == ENXIO, "116:5 opened (%s)", strerror(errno));
        unlink("/dev/snd/bogus");
    }

    /* not as a user; but through DRIHOST_NEW of a file root opened, after
       giving up root (a confined driver): yes */
    pid_t u = fork();
    if (u == 0) {
        int h0 = open("/dev/dri-host", O_RDWR);
        if (h0 < 0 || setuid(1000) < 0)
            _exit(3);
        if (open("/dev/dri-host", O_RDWR) >= 0)
            _exit(4);                   /* (0600 root: a user cannot open it) */
        int h1 = ioctl(h0, DRIHOST_NEW, O_CLOEXEC);
        struct drihost_register r = { DRIHOST_KIND_VIDEO, DRIHOST_ANY };
        long n = h1 < 0 ? -1 : ioctl(h1, DRIHOST_REGISTER_KIND, &r);
        if (n != 2)
            _exit(5);
        if (access("/dev/video2", F_OK) < 0)
            _exit(6);
        _exit(0);                       /* (its files close: video2 goes) */
    }
    int st;
    waitpid(u, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a confined server's DRIHOST_NEW (step %d)", WEXITSTATUS(st));
    CHECK(access("/dev/video2", F_OK) < 0, "video2 stayed after its server");
    u = fork();
    if (u == 0) {
        if (setuid(1000) < 0)
            _exit(3);
        int h = open("/dev/dri-host", O_RDWR);
        _exit(h < 0 ? 0 : 1);
    }
    waitpid(u, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a user opened /dev/dri-host");

    stop("/dev/video0", vs);
    stop("/dev/video1", vs2);
    stop("/dev/snd/controlC0", ss);
    CHECK(access("/dev/video0", F_OK) < 0 && access("/dev/video1", F_OK) < 0 &&
          access("/dev/snd/controlC0", F_OK) < 0 && access("/dev/snd/pcmC0D0p", F_OK) < 0,
          "nodes left after their servers went");
    /* and the number is free again */
    vs = start(DRIHOST_KIND_VIDEO, &v0);
    CHECK(vs > 0 && v0 == 0, "video0 not free again (%d)", v0);
    stop("/dev/video0", vs);

    printf(fails ? "devhosttest: FAIL\n" : "devhosttest: ok\n");
    return fails != 0;
}
