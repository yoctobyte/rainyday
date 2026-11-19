/* dmaforktest: pages mapped for a device's DMA stay the device's and the
   process's after a fork (ticket 0056). A driver (this process) maps its
   NVMe queues and a data page with VFIO_IOMMU_MAP_DMA, then forks, and
   only then writes a command into its submission queue: the device must
   fetch the parent's command (not the page as it was at the fork, now the
   child's) and the parent must see the device's completion and data. The
   child, meanwhile, has a copy of its own: the device's data does not
   appear in it. Then the same after mprotect read-only and writable again
   (a write fault with no fork: the page is not copied away from the
   device either). Before the fix the parent's first write copied the page,
   the device went on with the child's, and no completion came.

   Needs an IOMMU (type1): without one it says so and passes. Run by
   tools/vfiotest.sh after vfiotest (the same NVMe kept for the gate). On
   Linux: as vfiotest, with the device bound to vfio-pci and an IOMMU. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("dmaforktest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)
#define DIE(...) do { printf("dmaforktest: FAIL " __VA_ARGS__); printf("\n"); exit(1); } while (0)

static volatile uint8_t *bar;
static uint32_t dstrd;
static uint32_t rd32(int off) { return *(volatile uint32_t *)(bar + off); }
static void wr32(int off, uint32_t v) { *(volatile uint32_t *)(bar + off) = v; }
static void wr64(int off, uint64_t v) { wr32(off, (uint32_t)v); wr32(off + 4, (uint32_t)(v >> 32)); }

#define IOVA 0x100000
#define ASQ  0x0000                     /* pages of mem, at IOVA + these */
#define ACQ  0x1000
#define DATA 0x2000
#define QLEN 4

static uint8_t *mem;
static int tail, head, phase = 1;

static int wait_ready(int on)
{
    for (int i = 0; i < 2000; i++) {
        if ((rd32(0x1C) & 1) == on)
            return 0;
        usleep(1000);
    }
    return -1;
}

/* Identify (controller) with command id cid into the queue, from this
   process's memory; its completion polled for in the same memory. 1: the
   device answered with cid. */
static int identify(uint16_t cid)
{
    uint32_t c[16];
    memset(c, 0, sizeof c);
    c[0] = 0x06 | (uint32_t)cid << 16;
    uint64_t prp = IOVA + DATA;
    memcpy(&c[6], &prp, 8);
    c[10] = 1;
    memset(mem + DATA, 0, 4096);
    memcpy(mem + ASQ + 64 * tail, c, 64);
    tail = (tail + 1) % QLEN;
    __sync_synchronize();
    wr32(0x1000, (uint32_t)tail);
    volatile uint32_t *e = (volatile uint32_t *)(mem + ACQ + 16 * head);
    for (int i = 0; i < 2000; i++) {
        if (((e[3] >> 16) & 1) == (uint32_t)phase) {
            uint32_t got = e[3] & 0xFFFF, status = e[3] >> 17;
            if (++head == QLEN) {
                head = 0;
                phase ^= 1;
            }
            wr32(0x1000 + (4 << dstrd), (uint32_t)head);
            return got == cid && status == 0;
        }
        usleep(1000);
    }
    return 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    char group_path[300] = "";
    DIR *dir = opendir("/dev/vfio");
    struct dirent *de;
    while (dir && (de = readdir(dir)))
        if (de->d_name[0] >= '0' && de->d_name[0] <= '9')
            snprintf(group_path, sizeof group_path, "/dev/vfio/%s", de->d_name);
    if (dir)
        closedir(dir);
    if (!group_path[0]) {
        printf("dmaforktest: ok (no device behind an IOMMU: skipped)\n");
        return 0;
    }
    int container = open("/dev/vfio/vfio", O_RDWR);
    int group = open(group_path, O_RDWR);
    if (container < 0 || group < 0)
        DIE("open: %s", strerror(errno));
    if (ioctl(group, VFIO_GROUP_SET_CONTAINER, &container) < 0 || ioctl(container, VFIO_SET_IOMMU, VFIO_TYPE1v2_IOMMU) < 0)
        DIE("container: %s", strerror(errno));
    int dev = -1;
    for (int d = 0; d < 32 && dev < 0; d++) {
        char n[16];
        snprintf(n, sizeof n, "0000:00:%02x.0", d);
        dev = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, n);
    }
    if (dev < 0)
        DIE("GET_DEVICE_FD: %s", strerror(errno));
    struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    struct vfio_region_info b0 = { .argsz = sizeof b0, .index = VFIO_PCI_BAR0_REGION_INDEX };
    if (ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg) < 0 || ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &b0) < 0)
        DIE("regions: %s", strerror(errno));
    uint16_t cmd;
    pread(dev, &cmd, 2, (off_t)cfg.offset + 4);
    cmd |= 0x6;                         /* memory space, bus master */
    pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4);
    bar = mmap(0, b0.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)b0.offset);
    if (bar == MAP_FAILED)
        DIE("mmap BAR 0: %s", strerror(errno));
    dstrd = (uint32_t)(*(volatile uint64_t *)bar >> 32) & 0xF;

    /* the queues and the data page: private memory, mapped for the device */
    mem = mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(mem, 0, 3 * 4096);
    struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m, .flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE,
                                          .vaddr = (uintptr_t)mem, .iova = IOVA, .size = 3 * 4096 };
    if (ioctl(container, VFIO_IOMMU_MAP_DMA, &m) < 0)
        DIE("MAP_DMA: %s", strerror(errno));
    wr32(0x14, 0);
    if (wait_ready(0) < 0)
        DIE("controller would not stop");
    wr32(0x24, (QLEN - 1) << 16 | (QLEN - 1));
    wr64(0x28, IOVA + ASQ);
    wr64(0x30, IOVA + ACQ);
    wr32(0x14, 1 | 6 << 16 | 4 << 20);
    if (wait_ready(1) < 0)
        DIE("controller would not start (csts %#x)", rd32(0x1C));

    /* fork, then the parent writes its command */
    int go[2], res[2];
    if (pipe(go) < 0 || pipe(res) < 0)
        DIE("pipe");
    pid_t pid = fork();
    if (pid == 0) {
        char b;
        read(go[0], &b, 1);             /* (the parent's command done) */
        int clean = 1;
        for (int i = 0; i < 4096; i++)
            clean &= mem[DATA + i] == 0 && mem[ASQ + i] == 0;
        memset(mem, 0xEE, 3 * 4096);    /* (its own: the device never sees it) */
        b = (char)clean;
        write(res[1], &b, 1);
        _exit(0);
    }
    int ok = identify(0x1234);
    CHECK(ok, "after fork: no completion for the parent's command (the device has another page)");
    CHECK(memcmp(mem + DATA + 24, "QEMU", 4) == 0, "after fork: the device's data not in the parent's page");
    char b = 0;
    write(go[1], &b, 1);
    read(res[0], &b, 1);
    CHECK(b == 1, "the child's copy is the device's page");
    int st;
    waitpid(pid, &st, 0);

    /* read-only and writable again: the next write is not copied away */
    CHECK(mprotect(mem, 3 * 4096, PROT_READ) == 0 && mprotect(mem, 3 * 4096, PROT_READ | PROT_WRITE) == 0, "mprotect");
    CHECK(identify(0x4321), "after mprotect: no completion for the command");
    CHECK(memcmp(mem + DATA + 24, "QEMU", 4) == 0, "after mprotect: the device's data not in the page");
    /* and again after the child wrote its copy */
    CHECK(identify(0x5678) && memcmp(mem + DATA + 24, "QEMU", 4) == 0, "a third command");

    wr32(0x14, 0);
    wait_ready(0);
    struct vfio_iommu_type1_dma_unmap u = { .argsz = sizeof u, .iova = IOVA, .size = 3 * 4096 };
    CHECK(ioctl(container, VFIO_IOMMU_UNMAP_DMA, &u) == 0 && u.size == 3 * 4096, "UNMAP_DMA");
    close(dev);
    close(group);
    close(container);
    if (!fails)
        printf("dmaforktest: ok\n");
    return fails != 0;
}
