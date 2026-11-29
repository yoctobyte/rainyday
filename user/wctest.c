/* wctest: a gated display's VRAM mapped write-combining (Rainyday's WC
   alias of a prefetchable BAR, include/uapi/rainyday/vfio_wc.h): QEMU's
   bochs-display (1234:1111) kept for the gate. BAR 0 (its VRAM,
   prefetchable) maps both ways and both show the same bytes; BAR 2 (its
   registers) has no WC alias. The invariants (invariants=N) check each
   page's caching bits against its region. Without a gated display it
   says so and passes. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/vfio.h>
#include <rainyday/vfio_wc.h>
#include <rainyday/drihost.h>
#include <stdlib.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("wctest: FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    mkdir("/sys", 0755);                /* (the units' busybox has no mount: done here) */
    if (access("/sys/class", F_OK) < 0)
        mount("sysfs", "/sys", "sysfs", 0, 0);
    char gp[300] = "";
    DIR *d = opendir("/dev/vfio");
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (!strncmp(e->d_name, "noiommu-", 8) || (e->d_name[0] >= '0' && e->d_name[0] <= '9'))
            snprintf(gp, sizeof gp, "/dev/vfio/%s", e->d_name);
    if (d)
        closedir(d);
    if (!gp[0]) {
        printf("wctest: ok (no gated device)\n");
        return 0;
    }
    int cont = open("/dev/vfio/vfio", O_RDWR), group = open(gp, O_RDWR);
    int type = gp[10] == 'n' ? VFIO_NOIOMMU_IOMMU : VFIO_TYPE1v2_IOMMU;
    if (cont < 0 || group < 0 || ioctl(group, VFIO_GROUP_SET_CONTAINER, &cont) < 0 || ioctl(cont, VFIO_SET_IOMMU, type) < 0) {
        printf("wctest: FAIL: the gate: %s\n", strerror(errno));
        return 1;
    }
    int dev = -1;
    for (int s = 0; s < 32 && dev < 0; s++) {
        char n[16];
        snprintf(n, sizeof n, "0000:00:%02x.0", s);
        dev = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, n);
    }
    if (dev < 0) {
        printf("wctest: FAIL: no device in %s\n", gp);
        return 1;
    }
    struct vfio_region_info r0 = { .argsz = sizeof r0, .index = VFIO_PCI_BAR0_REGION_INDEX };
    struct vfio_region_info r2 = { .argsz = sizeof r2, .index = VFIO_PCI_BAR2_REGION_INDEX };
    CHECK(ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &r0) == 0 && r0.size >= (1 << 20), "BAR 0 (%llu bytes)",
          (unsigned long long)r0.size);
    CHECK(ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &r2) == 0 && r2.size, "BAR 2");
    if (fails)
        return 1;
    /* memory decoding on (the owner's to do, as on Linux: PCI_COMMAND bit 1) */
    struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    uint16_t cmd = 0;
    CHECK(ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg) == 0 && pread(dev, &cmd, 2, cfg.offset + 4) == 2, "config space");
    cmd |= 2;
    CHECK(pwrite(dev, &cmd, 2, cfg.offset + 4) == 2, "enabling memory decoding");
    volatile uint32_t *uc = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, dev, r0.offset);
    volatile uint32_t *wc = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, dev, RAINYDAY_VFIO_WC_OFFSET(0));
    CHECK(uc != MAP_FAILED && wc != MAP_FAILED, "mapping VRAM: %s", strerror(errno));
    if (uc != MAP_FAILED && wc != MAP_FAILED) {
        for (int i = 0; i < (1 << 18); i += 997)
            wc[i] = 0xC0DE0000u + (uint32_t)i;
        __sync_synchronize();           /* (sfence: the combined writes out) */
        int bad = 0;
        for (int i = 0; i < (1 << 18); i += 997)
            bad += uc[i] != 0xC0DE0000u + (uint32_t)i;
        CHECK(bad == 0, "%d words written write-combined read back otherwise", bad);
        uc[5] = 0x12345678;
        CHECK(wc[5] == 0x12345678, "the WC mapping does not see the uncached write");
        /* mprotect and mremap keep the device's cache type (invariants=1
           checks every entry: they had become cacheable, the second audit) */
        CHECK(mprotect((void *)uc, 1 << 20, PROT_READ) == 0 && mprotect((void *)uc, 1 << 20, PROT_READ | PROT_WRITE) == 0,
              "mprotect of VRAM: %s", strerror(errno));
        uc[6] = 0x5a5a5a5a;
        volatile uint32_t *mv = mremap((void *)uc, 1 << 20, 1 << 20, MREMAP_MAYMOVE | MREMAP_FIXED,
                                       (char *)wc + (2 << 20));
        CHECK(mv != MAP_FAILED && mv[6] == 0x5a5a5a5a && wc[6] == 0x5a5a5a5a, "mremap of VRAM: %s", strerror(errno));
        if (mv != MAP_FAILED)
            uc = mv;
    }
    void *regs = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, dev, RAINYDAY_VFIO_WC_OFFSET(2));
    CHECK(regs == MAP_FAILED && errno == EINVAL, "BAR 2 (registers) mapped write-combining");
    void *beyond = mmap(0, 4096, PROT_READ, MAP_SHARED, dev, RAINYDAY_VFIO_WC_OFFSET(0) + r0.size);
    CHECK(beyond == MAP_FAILED, "a WC mapping past BAR 0's end");
    /* a server for this card: its sysfs entries under the PCI function, as
       libdrm finds them (dev/char/226:N/device, its subsystem "pci") */
    int h = open("/dev/dri-host", O_RDWR);
    CHECK(h >= 0 && ioctl(h, DRIHOST_DEVICE, dev) == 0 && ioctl(h, DRIHOST_REGISTER, 1) == 0, "registering card1: %s",
          strerror(errno));
    static char rp[4096], sub[4096];
    char ven[16] = "";
    CHECK(realpath("/sys/dev/char/226:1/device", rp) && strstr(rp, "/sys/devices/pci0000:00/0000:00:"), "card1's device [%s]", rp);
    CHECK(realpath("/sys/dev/char/226:1/device/subsystem", sub) && !strcmp(sub, "/sys/bus/pci"), "its subsystem [%s]", sub);
    int vf = open("/sys/dev/char/226:129/device/vendor", O_RDONLY);
    CHECK(vf >= 0 && read(vf, ven, sizeof ven - 1) > 0 && !strcmp(ven, "0x1234\n"), "renderD129's device's vendor [%s]", ven);
    close(vf);
    CHECK(access("/sys/dev/char/226:1/device/revision", R_OK) == 0, "the device's revision file");
    CHECK(ioctl(h, DRIHOST_DEVICE, 0) == -1, "a descriptor that is no gated device named as the card");
    close(h);
    CHECK(access("/sys/class/drm/card1", F_OK) == -1 && access(rp, F_OK) == 0, "card1 still in sysfs once its server ended");
    if (!fails)
        printf("wctest: ok (VRAM %llu MiB, write-combining)\n", (unsigned long long)(r0.size >> 20));
    return fails != 0;
}
