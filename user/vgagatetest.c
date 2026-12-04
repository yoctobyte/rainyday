/* Rainyday: the gate's legacy VGA ports (VFIO_PCI_VGA_REGION_INDEX, as
   Linux's vfio-pci): QEMU's standard VGA (1234:1111, the device decoding
   legacy VGA) kept for the gate; its region 8 is the ports 0x3B0-0x3BB and
   0x3C0-0x3DF at their own offsets: the sequencer's index written and read
   back, its register 1 read and put back (i915's VGA plane blanking does
   this); other offsets (the memory window, 0x3E0, 0x3BC) and 4-byte access
   refused. A device that is not a display (the NVMe kept beside it) has no
   VGA region. "none": with a second VGA card (two candidates) and a display
   that is not VGA-compatible, no gated device has them. "giveback": all
   given back untouched with the invariants' audit on (invariants=1).
   tools/vgagatetest.sh runs it. Prints "vgagatetest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/vfio.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("vgagatetest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad = 1; } } while (0)

/* a device fd for vendor:device in any group, its container set up */
static int open_dev(uint32_t vd, int *type1_out)
{
    DIR *dd = opendir("/dev/vfio");
    struct dirent *e;
    while (dd && (e = readdir(dd))) {
        int t1 = e->d_name[0] >= '0' && e->d_name[0] <= '9';
        if (!t1 && strncmp(e->d_name, "noiommu-", 8))
            continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/vfio/%s", e->d_name);
        int c = open("/dev/vfio/vfio", O_RDWR), g = open(p, O_RDWR);
        if (c < 0 || g < 0 || ioctl(g, VFIO_GROUP_SET_CONTAINER, &c) < 0 ||
            ioctl(c, VFIO_SET_IOMMU, t1 ? VFIO_TYPE1v2_IOMMU : VFIO_NOIOMMU_IOMMU) < 0) {
            close(c);
            close(g);
            continue;
        }
        for (int s = 0; s < 32; s++) {
            char n[16];
            snprintf(n, sizeof n, "0000:00:%02x.0", s);
            int fd = ioctl(g, VFIO_GROUP_GET_DEVICE_FD, n);
            if (fd < 0)
                continue;
            struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
            uint32_t id = 0;
            if (ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &cfg) == 0 && pread(fd, &id, 4, (off_t)cfg.offset) == 4 &&
                id == vd) {
                *type1_out = t1;
                closedir(dd);
                return fd;
            }
            close(fd);
        }
        close(g);
        close(c);
    }
    if (dd)
        closedir(dd);
    return -1;
}

/* "none": every gated device (two VGA cards and a display that is not
   VGA-compatible) without the VGA ports: none is the one decoder */
static int none(void)
{
    DIR *dd = opendir("/dev/vfio");
    struct dirent *e;
    int seen = 0;
    while (dd && (e = readdir(dd))) {
        int t1 = e->d_name[0] >= '0' && e->d_name[0] <= '9';
        if (!t1 && strncmp(e->d_name, "noiommu-", 8))
            continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/vfio/%s", e->d_name);
        int c = open("/dev/vfio/vfio", O_RDWR), g = open(p, O_RDWR);
        if (c < 0 || g < 0 || ioctl(g, VFIO_GROUP_SET_CONTAINER, &c) < 0 ||
            ioctl(c, VFIO_SET_IOMMU, t1 ? VFIO_TYPE1v2_IOMMU : VFIO_NOIOMMU_IOMMU) < 0)
            continue;
        for (int s = 0; s < 32; s++) {
            char n[16];
            snprintf(n, sizeof n, "0000:00:%02x.0", s);
            int fd = ioctl(g, VFIO_GROUP_GET_DEVICE_FD, n);
            if (fd < 0)
                continue;
            struct vfio_region_info r = { .argsz = sizeof r, .index = VFIO_PCI_VGA_REGION_INDEX };
            uint8_t v;
            CHECK(ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &r) == 0 && r.size == 0, "%s has the VGA ports (%#llx)", n,
                  (unsigned long long)r.size);
            CHECK(pread(fd, &v, 1, (off_t)r.offset + 0x3C4) < 0, "%s reached port 0x3C4", n);
            seen++;
        }
    }
    CHECK(seen >= 3, "only %d gated devices seen", seen);
    if (!bad)
        printf("vgagatetest: ok (none of %d has the ports)\n", seen);
    return bad;
}

/* "giveback": every gated device given back untouched (the way back of
   rainyday-gpud), then many returns to user mode: with invariants=1 the
   gate's audit runs on each, and a device given back is not a gated one */
static int giveback(void)
{
    int back = 0;
    for (int s = 0; s < 32; s++) {
        char n[16];
        int len = snprintf(n, sizeof n, "0000:00:%02x.0", s);
        int fd = open("/sys/bus/pci/drivers/vfio-pci/unbind", O_WRONLY);
        if (fd >= 0 && write(fd, n, (size_t)len) == len)
            back++;
        if (fd >= 0)
            close(fd);
    }
    CHECK(back >= 2, "only %d devices given back", back);
    for (int i = 0; i < 2000; i++) {
        getpid();
        if (i % 100 == 0)
            usleep(1000);
    }
    if (!bad)
        printf("vgagatetest: ok (%d given back, the audit still content)\n", back);
    return bad;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "giveback"))
        return giveback();
    if (argc > 1 && !strcmp(argv[1], "none"))
        return none();
    int t1, vga = open_dev(0x11111234, &t1);
    if (vga < 0) {
        printf("vgagatetest: FAIL no gated 1234:1111 (errno %d)\n", errno);
        return 1;
    }
    struct vfio_region_info r = { .argsz = sizeof r, .index = VFIO_PCI_VGA_REGION_INDEX };
    CHECK(ioctl(vga, VFIO_DEVICE_GET_REGION_INFO, &r) == 0 && r.size == 0xC0000 &&
          (r.flags & (VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE)) ==
              (VFIO_REGION_INFO_FLAG_READ | VFIO_REGION_INFO_FLAG_WRITE), "VGA region info (size %#llx flags %#x)",
          (unsigned long long)r.size, r.flags);
    /* the I/O space decoding on (the owner's to ask) */
    struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    uint16_t cmd = 0;
    ioctl(vga, VFIO_DEVICE_GET_REGION_INFO, &cfg);
    if (pread(vga, &cmd, 2, (off_t)cfg.offset + 4) != 2)
        cmd = 0;
    cmd |= 1;
    if (pwrite(vga, &cmd, 2, (off_t)cfg.offset + 4) != 2)
        printf("vgagatetest: (the command register not written)\n");
    off_t at = (off_t)r.offset;
    uint8_t v = 1, got = 0xFF, sr1 = 0;
    CHECK(pwrite(vga, &v, 1, at + 0x3C4) == 1, "write the sequencer index");
    CHECK(pread(vga, &got, 1, at + 0x3C4) == 1 && (got & 0x1F) == 1, "the sequencer index read back: %#x", got);
    CHECK(pread(vga, &sr1, 1, at + 0x3C5) == 1, "read sequencer register 1");
    uint8_t on = sr1 | 0x20, back = 0;
    CHECK(pwrite(vga, &on, 1, at + 0x3C5) == 1 && pread(vga, &back, 1, at + 0x3C5) == 1 && back == on,
          "screen-off bit set and read back (%#x, want %#x)", back, on);
    CHECK(pwrite(vga, &sr1, 1, at + 0x3C5) == 1, "register 1 put back");
    uint16_t w = 0x0101;
    CHECK(pwrite(vga, &w, 2, at + 0x3C4) == 2, "a word to the index and data pair");
    uint32_t l = 0;
    CHECK(pread(vga, &l, 4, at + 0x3C4) < 0 && errno == EINVAL, "4 bytes refused");
    CHECK(pread(vga, &v, 1, at + 0xA0000) < 0 && errno == EINVAL, "the memory window refused");
    CHECK(pread(vga, &v, 1, at + 0x3E0) < 0 && errno == EINVAL, "0x3E0 refused");
    CHECK(pread(vga, &v, 1, at + 0x3BC) < 0 && errno == EINVAL, "0x3BC refused");
    CHECK(pread(vga, &v, 1, at + 0x80) < 0 && errno == EINVAL, "port 0x80 refused");
    int nvme = open_dev(0x00101b36, &t1);
    if (nvme >= 0) {
        struct vfio_region_info n = { .argsz = sizeof n, .index = VFIO_PCI_VGA_REGION_INDEX };
        CHECK(ioctl(nvme, VFIO_DEVICE_GET_REGION_INFO, &n) == 0 && n.size == 0, "the NVMe has a VGA region (%#llx)",
              (unsigned long long)n.size);
        CHECK(pread(nvme, &v, 1, (off_t)n.offset + 0x3C4) < 0, "the NVMe reached the VGA ports");
    } else {
        printf("vgagatetest: FAIL no gated NVMe beside it\n");
        bad = 1;
    }
    if (!bad)
        printf("vgagatetest: ok\n");
    return bad;
}
