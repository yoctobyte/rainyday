/* fbtest: /dev/fb0 as Linux's fbdev offers it: the screen information,
   a pixel written and read back through write/read and through a shared
   mapping, and the console's KDSETMODE. Without a framebuffer (a text
   screen, a serial-only machine) there is no /dev/fb0: it says so and passes.
   FB_FILL=rrggbb (32 bits a pixel only): then the whole screen painted that
   colour through a mapping, the console kept off it (KD_GRAPHICS), held
   for FB_HOLD seconds (5) after "fbtest: filled" (tools/drmtest.sh: what
   a display driver's /dev/fb0 shows). */
#include <stdlib.h>
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("fbtest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        printf("fbtest: ok (no framebuffer: %s)\n", strerror(errno));
        return 0;
    }
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    CHECK(ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0, "VSCREENINFO %s", strerror(errno));
    CHECK(ioctl(fd, FBIOGET_FSCREENINFO, &x) == 0, "FSCREENINFO %s", strerror(errno));
    CHECK(v.xres && v.yres && v.bits_per_pixel >= 16, "mode %ux%u %u", v.xres, v.yres, v.bits_per_pixel);
    CHECK(x.visual == FB_VISUAL_TRUECOLOR && x.line_length >= v.xres * (v.bits_per_pixel / 8),
          "visual %u line %u", x.visual, x.line_length);
    CHECK(x.smem_len >= x.line_length * v.yres, "smem_len %u", x.smem_len);
    CHECK(ioctl(fd, FBIOPUT_VSCREENINFO, &v) == 0, "PUT same mode %s", strerror(errno));
    struct fb_var_screeninfo w = v;
    w.xres = v.xres + 8;
    CHECK(ioctl(fd, FBIOPUT_VSCREENINFO, &w) < 0 && errno == EINVAL, "PUT other mode accepted");

    int tty = open("/dev/tty0", O_RDWR);
    int mode = -1;
    if (tty >= 0) {
        CHECK(ioctl(tty, KDSETMODE, KD_GRAPHICS) == 0, "KDSETMODE %s", strerror(errno));
        CHECK(ioctl(tty, KDGETMODE, &mode) == 0 && mode == KD_GRAPHICS, "KDGETMODE %d", mode);
    }

    /* a pixel through write/read, at row 10 */
    off_t at = (off_t)x.line_length * 10 + 4 * 3;
    uint32_t px = 0x00336699, back = 0;
    CHECK(pwrite(fd, &px, 4, at) == 4, "pwrite %s", strerror(errno));
    CHECK(pread(fd, &back, 4, at) == 4 && back == px, "pread %#x", back);
    CHECK(pread(fd, &back, 4, x.smem_len) == 0, "read past the end");

    /* the same pixels through a mapping */
    uint8_t *m = mmap(0, x.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(m != MAP_FAILED, "mmap %s", strerror(errno));
    if (m != MAP_FAILED) {
        CHECK(*(uint32_t *)(m + at) == px, "mapped pixel %#x", *(uint32_t *)(m + at));
        unsigned bpp = v.bits_per_pixel / 8;            /* 2, 3 or 4 bytes a pixel */
        for (unsigned y = 0; y < v.yres / 4; y++)       /* a band, drawn */
            for (unsigned i = 0; i < v.xres; i++) {
                uint32_t c = 0x00204080 + (i & 0x3F);
                memcpy(m + y * x.line_length + i * bpp, &c, bpp);
            }
        uint32_t want = 0x00204085;
        back = 0;
        CHECK(pread(fd, &back, bpp, (off_t)bpp * 5) == (ssize_t)bpp && memcmp(&back, &want, bpp) == 0,
              "drawn %#x", back);
        if (fork() == 0) {                              /* a child shares it */
            *(uint32_t *)(m + at) = 0x00ABCDEF;
            _exit(0);
        }
        wait(0);
        CHECK(*(uint32_t *)(m + at) == 0x00ABCDEF, "child's pixel %#x", *(uint32_t *)(m + at));
        munmap(m, x.smem_len);
    }
    CHECK(mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED, "private mapping allowed");

    const char *fill = getenv("FB_FILL");
    if (fill && v.bits_per_pixel == 32) {
        uint32_t c = (uint32_t)strtoul(fill, 0, 16);
        uint8_t *m = mmap(0, x.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        CHECK(m != MAP_FAILED, "mmap to fill: %s", strerror(errno));
        if (m != MAP_FAILED) {
            if (tty >= 0)
                ioctl(tty, KDSETMODE, KD_GRAPHICS);
            for (unsigned y = 0; y < v.yres; y++)
                for (unsigned i = 0; i < v.xres; i++)
                    *(uint32_t *)(m + y * x.line_length + i * 4) = c;
            printf("fbtest: filled %06x\n", c);
            fflush(stdout);
            sleep(getenv("FB_HOLD") ? (unsigned)atoi(getenv("FB_HOLD")) : 5);
            munmap(m, x.smem_len);
        }
    }
    if (tty >= 0) {
        CHECK(ioctl(tty, KDSETMODE, KD_TEXT) == 0, "KD_TEXT");
        close(tty);
    }
    close(fd);
    if (!fails)
        printf("fbtest: ok (%ux%u, %u bits)\n", v.xres, v.yres, v.bits_per_pixel);
    return fails != 0;
}
