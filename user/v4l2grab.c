/* v4l2grab: a V4L2 capture check, the way programs use a camera (mmap
   streaming). Lists the device's formats and sizes, sets one, streams N
   frames, checks each MJPEG frame is a whole JPEG (FFD8 ... FFD9), says
   the rate, and writes the last frame to a file.
     v4l2grab [-d /dev/video0] [-f MJPG|YUYV] [-s 640x480] [-n 60] [-o out.jpg]
   Runs on Linux and on Rainyday alike (ticket 0089). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    const char *dev = "/dev/video0", *out = 0, *fmt = "MJPG";
    int w = 640, h = 480, n = 60;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-d")) dev = argv[i + 1];
        else if (!strcmp(argv[i], "-f")) fmt = argv[i + 1];
        else if (!strcmp(argv[i], "-s")) sscanf(argv[i + 1], "%dx%d", &w, &h);
        else if (!strcmp(argv[i], "-n")) n = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "-o")) out = argv[i + 1];
    }
    int fd = open(dev, O_RDWR);
    if (fd < 0) {
        printf("v4l2grab: %s: %s\n", dev, strerror(errno));
        return 1;
    }
    struct v4l2_capability cap;
    if (ioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
        printf("v4l2grab: QUERYCAP: %s\n", strerror(errno));
        return 1;
    }
    printf("v4l2grab: %s: driver %s, card %s, bus %s, caps %#x\n", dev, cap.driver, cap.card, cap.bus_info,
           cap.device_caps);
    for (struct v4l2_fmtdesc d = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE }; ioctl(fd, VIDIOC_ENUM_FMT, &d) == 0; d.index++) {
        printf("v4l2grab: format %.4s (%s):", (char *)&d.pixelformat, d.description);
        for (struct v4l2_frmsizeenum s = { .pixel_format = d.pixelformat }; ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) == 0; s.index++) {
            struct v4l2_frmivalenum v = { .pixel_format = d.pixelformat, .width = s.discrete.width, .height = s.discrete.height };
            int fps = ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &v) == 0 && v.discrete.numerator ?
                      (int)(v.discrete.denominator / v.discrete.numerator) : 0;
            printf(" %ux%u@%d", s.discrete.width, s.discrete.height, fps);
        }
        printf("\n");
    }
    struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    f.fmt.pix.width = (unsigned)w;
    f.fmt.pix.height = (unsigned)h;
    memcpy(&f.fmt.pix.pixelformat, fmt, 4);
    if (ioctl(fd, VIDIOC_S_FMT, &f) < 0) {
        printf("v4l2grab: S_FMT: %s\n", strerror(errno));
        return 1;
    }
    printf("v4l2grab: set %.4s %ux%u, sizeimage %u\n", (char *)&f.fmt.pix.pixelformat, f.fmt.pix.width,
           f.fmt.pix.height, f.fmt.pix.sizeimage);
    struct v4l2_streamparm sp = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    if (ioctl(fd, VIDIOC_G_PARM, &sp) == 0 && sp.parm.capture.timeperframe.numerator)
        printf("v4l2grab: interval %u/%u\n", sp.parm.capture.timeperframe.numerator, sp.parm.capture.timeperframe.denominator);
    struct v4l2_requestbuffers rb = { .count = 4, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 2) {
        printf("v4l2grab: REQBUFS: %s (%u)\n", strerror(errno), rb.count);
        return 1;
    }
    void *mem[8];
    unsigned len[8];
    for (unsigned i = 0; i < rb.count; i++) {
        struct v4l2_buffer b = { .index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
        if (ioctl(fd, VIDIOC_QUERYBUF, &b) < 0) {
            printf("v4l2grab: QUERYBUF: %s\n", strerror(errno));
            return 1;
        }
        len[i] = b.length;
        mem[i] = mmap(0, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        if (mem[i] == MAP_FAILED || ioctl(fd, VIDIOC_QBUF, &b) < 0) {
            printf("v4l2grab: mmap/QBUF: %s\n", strerror(errno));
            return 1;
        }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        printf("v4l2grab: STREAMON: %s\n", strerror(errno));
        return 1;
    }
    double t0 = 0;
    int good = 0, bad = 0, errs = 0;
    unsigned last_seq = 0, skipped = 0;
    for (int k = 0; k < n; k++) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 5000) <= 0) {
            printf("v4l2grab: no frame in 5 s (after %d)\n", k);
            break;
        }
        struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
        if (ioctl(fd, VIDIOC_DQBUF, &b) < 0) {
            printf("v4l2grab: DQBUF: %s\n", strerror(errno));
            break;
        }
        if (k == 0)
            t0 = now();
        else if (b.sequence != last_seq + 1)
            skipped += b.sequence - last_seq - 1;
        last_seq = b.sequence;
        const unsigned char *m = mem[b.index];
        int ok = b.bytesused > 4;
        if (!memcmp(fmt, "MJPG", 4)) {
            unsigned e = b.bytesused;
            while (e > 2 && m[e - 1] == 0)       /* (padding after the end marker) */
                e--;
            ok = ok && m[0] == 0xFF && m[1] == 0xD8 && m[e - 2] == 0xFF && m[e - 1] == 0xD9;
        } else {
            ok = ok && b.bytesused == f.fmt.pix.sizeimage;
        }
        good += ok;
        bad += !ok;
        errs += (b.flags & V4L2_BUF_FLAG_ERROR) != 0;
        if (k == n - 1 && out) {
            FILE *o = fopen(out, "wb");
            if (o) {
                fwrite(m, 1, b.bytesused, o);
                fclose(o);
            }
        }
        if (k < 3 || k == n - 1)
            printf("v4l2grab: frame %d: buffer %u, %u bytes, seq %u%s\n", k, b.index, b.bytesused, b.sequence,
                   ok ? "" : " (not whole)");
        if (ioctl(fd, VIDIOC_QBUF, &b) < 0) {
            printf("v4l2grab: QBUF: %s\n", strerror(errno));
            break;
        }
    }
    double dt = now() - t0;
    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count; i++)
        munmap(mem[i], len[i]);
    close(fd);
    printf("v4l2grab: %d whole, %d not, %d flagged in error, %u skipped by sequence; %.1f frames/s\n", good, bad, errs,
           skipped, good + bad > 1 ? (good + bad - 1) / dt : 0.0);
    printf(good > 0 && bad == 0 ? "v4l2grab: ok\n" : "v4l2grab: FAIL\n");
    return !(good > 0 && bad == 0);
}
