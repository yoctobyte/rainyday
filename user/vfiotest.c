/* vfiotest: the device gate, as a userland driver uses it. An NVMe
   controller kept for the gate (vfio-pci.ids=1b36:0010) is driven from
   this process alone, through Linux's VFIO interface in no-IOMMU mode:
   container, group, device; BAR 0 mapped; DMA memory from MAP_HUGETLB
   with its addresses from /proc/self/pagemap; an admin queue and an I/O
   queue with MSI-X interrupts delivered to eventfds. It reads block 0 and
   checks the pattern the host wrote there ("RAINYDAY-VFIO-TEST"), gives the
   device back and checks that it was reset. Also: a user who does not own
   the group's node is refused, an owner without CAP_SYS_RAWIO is refused,
   and a second opener is refused. The MSI-X table is the kernel's: pread
   gives all ones there, and a pwrite to it is dropped (ticket 0033).
   With an IOMMU (/dev/vfio/N): type1, ordinary memory mapped with
   VFIO_IOMMU_MAP_DMA; any owner may open it only with interrupt remapping
   as well (without, its device could raise any interrupt: CAP_SYS_RAWIO,
   ticket 0033); and the device is pointed at
   a page mapped only for reading and at an address nothing is mapped at:
   the page stays as it was (and the kernel logs both blocked writes).
   With interrupt remapping too: the device writes a remappable interrupt
   message naming another source's entry (the keyboard's I/O APIC line),
   and the IOMMU refuses it (as not from that entry's requester; QEMU's
   NVMe writes carry no requester id and are split, so the reason it logs
   varies).
   The configuration space the kernel keeps (ticket 0035), checked against
   the device's own (/sys/bus/pci/devices/NAME/config): the owner's INTx
   disable does not reach the device (a shared line would storm), nor
   D3hot (the device stays in D0, its BARs answering); an FLR asked for
   in Device Control is the kernel's reset (the controller is reset, its
   BARs where they were), and so is VFIO_DEVICE_RESET; Device Control's
   payload sizes and phantom functions are the owner's view only.

   On Linux: modprobe vfio-pci, echo 1 >
   /sys/module/vfio/parameters/enable_unsafe_noiommu_mode, bind the NVMe
   device to vfio-pci, then run it as root (with hugepages reserved). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("vfiotest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)
#define DIE(...) do { printf("vfiotest: FAIL " __VA_ARGS__); printf("\n"); exit(1); } while (0)

static char group_path[300];
static int type1;                       /* an IOMMU: /dev/vfio/N and VFIO_TYPE1v2_IOMMU */

static int find_group(void)
{
    DIR *d = opendir("/dev/vfio");
    struct dirent *e;
    if (!d)
        return -1;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "noiommu-", 8) || (e->d_name[0] >= '0' && e->d_name[0] <= '9')) {
            type1 = e->d_name[0] != 'n';
            snprintf(group_path, sizeof group_path, "/dev/vfio/%s", e->d_name);
            closedir(d);
            return 0;
        }
    closedir(d);
    return -1;
}

/* the kernel said the device's interrupts are confined too (VT-d's remapping, ARM's ITS) */
static int remapped(void)
{
    static char log[1 << 20];
    int n = klogctl(3, log, sizeof log - 1);    /* SYSLOG_ACTION_READ_ALL */
    return n > 0 && (log[n] = 0, strstr(log, "confines its DMA and interrupts") != 0);
}

/* opened by uid 1000 in a child: the error it got */
static int open_as_user(int chown_first)
{
    if (chown_first)
        chown(group_path, 1000, 1000);
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) < 0 || setuid(1000) < 0)
            _exit(99);
        int fd = open(group_path, O_RDWR);
        _exit(fd >= 0 ? 0 : errno);
    }
    int st;
    waitpid(pid, &st, 0);
    if (chown_first)
        chown(group_path, 0, 0);
    return WEXITSTATUS(st);
}

/* ---- the device ---- */

static volatile uint8_t *bar;

/* BAR 0's MSI-X table (QEMU's NVMe has it there): pread all ones, a pwrite
   dropped (the mapped BAR shows the entry as it was) */
static void msix_kept(int dev, uint64_t cfg_off, uint64_t bar_off)
{
    uint8_t c[256];
    if (pread(dev, c, 256, (off_t)cfg_off) != 256)
        return;
    int at = c[0x34];
    for (int i = 0; at && i < 48 && c[at] != 0x11; i++)
        at = c[at + 1];
    if (!at || c[at] != 0x11) {
        printf("vfiotest: (no MSI-X: its table not checked)\n");
        return;
    }
    uint32_t tbl;
    memcpy(&tbl, c + at + 4, 4);
    if (tbl & 7)
        return;                         /* (not in BAR 0) */
    uint64_t o = bar_off + (tbl & ~7u);
    uint8_t e[16], ones[16], before[16] __attribute__((aligned(4))), after[16] __attribute__((aligned(4)));
    memset(ones, 0xFF, 16);
    for (int i = 0; i < 16; i += 4)     /* (its registers: whole words, never bytes) */
        *(uint32_t *)(before + i) = *(volatile uint32_t *)(bar + (tbl & ~7u) + i);
    if (pread(dev, e, 16, (off_t)o) != 16 || memcmp(e, ones, 16)) {
        printf("vfiotest: FAIL the MSI-X table read through the region\n");
        fails++;
    }
    uint8_t forged[16] = { 0x00, 0x00, 0xE0, 0xFE, 0, 0, 0, 0, 0x21, 0, 0, 0, 0, 0, 0, 0 };
    pwrite(dev, forged, 16, (off_t)o);
    for (int i = 0; i < 16; i += 4)
        *(uint32_t *)(after + i) = *(volatile uint32_t *)(bar + (tbl & ~7u) + i);
    if (memcmp(before, after, 16)) {
        printf("vfiotest: FAIL the MSI-X table written through the region\n");
        fails++;
    }
}

/* the device's own configuration space, as /sys has it: 32 bits at off */
static uint32_t phys32(const char *name, int off)
{
    char p[128];
    uint32_t v = 0xFFFFFFFFu;
    snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/config", name);
    int fd = open(p, O_RDONLY);
    if (fd < 0 && errno == ENOENT) {    /* (a bare test system: /sys not there yet) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
        fd = open(p, O_RDONLY);
    }
    if (fd < 0 || pread(fd, &v, 4, off) != 4)
        printf("vfiotest: FAIL %s: %s\n", p, strerror(errno)), fails++;
    if (fd >= 0)
        close(fd);
    return v;
}

static int container, group, dev;
static uint8_t *mem;                    /* 2 MiB: without an IOMMU, physically contiguous */
static uint64_t mem_pa;                 /* its bus address: physical, or where MAP_DMA put it */
#define IOVA 0x100000
static uint32_t dstrd;
static int ev_admin, ev_io;
static int intx;                        /* "vfiotest intx": its line interrupt, not MSI-X */

static void intx_unmask(void)
{
    struct vfio_irq_set u = { .argsz = sizeof u, .flags = VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_UNMASK,
                              .index = VFIO_PCI_INTX_IRQ_INDEX, .start = 0, .count = 1 };
    if (ioctl(dev, VFIO_DEVICE_SET_IRQS, &u) < 0) {
        printf("vfiotest: FAIL INTx unmask: %s\n", strerror(errno));
        fails++;
    }
}

static uint64_t pa_of(void *va)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    uint64_t e = 0;
    if (fd < 0 || pread(fd, &e, 8, (uint64_t)(uintptr_t)va / 4096 * 8) != 8)
        DIE("pagemap: %s", strerror(errno));
    close(fd);
    if (!(e >> 63 & 1))
        DIE("pagemap: %p not present", va);
    return (e & ((1ULL << 55) - 1)) * 4096 + ((uintptr_t)va & 4095);
}

static uint32_t rd32(int off) { return *(volatile uint32_t *)(bar + off); }
static uint64_t rd64(int off) { return rd32(off) | (uint64_t)rd32(off + 4) << 32; }
static void wr32(int off, uint32_t v) { *(volatile uint32_t *)(bar + off) = v; }
static void wr64(int off, uint64_t v) { wr32(off, (uint32_t)v); wr32(off + 4, (uint32_t)(v >> 32)); }

static int wait_ready(int on)
{
    for (int i = 0; i < 2000; i++) {
        if ((rd32(0x1C) & 1) == on)
            return 0;
        usleep(1000);
    }
    return -1;
}

static void doorbell(int qid, int cq, uint32_t v)
{
    wr32(0x1000 + (2 * qid + cq) * (4 << dstrd), v);
}

#define ASQ   0x0000
#define ACQ   0x1000
#define IOSQ  0x2000
#define IOCQ  0x3000
#define IDBUF 0x4000
#define DATA  0x5000
#define QLEN  16

static void prp1(uint32_t *c, uint64_t pa)
{
    memcpy(&c[6], &pa, 8);
}

static int sq_tail[2], cq_head[2], phase[2] = { 1, 1 };

/* a command to queue qid, then its completion (after its interrupt) */
static int command(int qid, const uint32_t *cmd16)
{
    uint8_t *sq = mem + (qid ? IOSQ : ASQ), *cq = mem + (qid ? IOCQ : ACQ);
    int ev = qid ? ev_io : ev_admin;
    memcpy(sq + 64 * sq_tail[qid], cmd16, 64);
    sq_tail[qid] = (sq_tail[qid] + 1) % QLEN;
    __sync_synchronize();
    doorbell(qid, 0, (uint32_t)sq_tail[qid]);
    struct pollfd p = { ev, POLLIN, 0 };
    if (poll(&p, 1, 3000) != 1) {
        printf("vfiotest: FAIL no interrupt for queue %d (csts %#x)\n", qid, rd32(0x1C));
        fails++;
        return -1;
    }
    uint64_t n;
    read(ev, &n, 8);
    volatile uint32_t *e = (volatile uint32_t *)(cq + 16 * cq_head[qid]);
    if (((e[3] >> 16) & 1) != (uint32_t)phase[qid]) {
        printf("vfiotest: FAIL an interrupt but no completion on queue %d\n", qid);
        fails++;
        return -1;
    }
    int status = (int)(e[3] >> 17);
    if (++cq_head[qid] == QLEN) {
        cq_head[qid] = 0;
        phase[qid] ^= 1;
    }
    doorbell(qid, 1, (uint32_t)cq_head[qid]);
    if (intx)
        intx_unmask();
    return status;
}

static void set_irq(int index, int vec, int fd)
{
    char buf[sizeof(struct vfio_irq_set) + 4];
    struct vfio_irq_set *s = (struct vfio_irq_set *)buf;
    s->argsz = sizeof buf;
    s->flags = VFIO_IRQ_SET_DATA_EVENTFD | VFIO_IRQ_SET_ACTION_TRIGGER;
    s->index = (uint32_t)index;
    s->start = (uint32_t)vec;
    s->count = 1;
    memcpy(s->data, &fd, 4);
    CHECK(ioctl(dev, VFIO_DEVICE_SET_IRQS, s) == 0, "SET_IRQS vector %d: %s", vec, strerror(errno));
}

static int open_device(char *name)
{
    container = open("/dev/vfio/vfio", O_RDWR);
    if (container < 0)
        DIE("open /dev/vfio/vfio: %s", strerror(errno));
    CHECK(ioctl(container, VFIO_GET_API_VERSION) == VFIO_API_VERSION, "API version");
    int type = type1 ? VFIO_TYPE1v2_IOMMU : VFIO_NOIOMMU_IOMMU;
    CHECK(ioctl(container, VFIO_CHECK_EXTENSION, type) == 1, "no extension %d", type);
    CHECK(ioctl(container, VFIO_CHECK_EXTENSION, type1 ? VFIO_NOIOMMU_IOMMU : VFIO_TYPE1v2_IOMMU) == 0,
          "both kinds of container");
    group = open(group_path, O_RDWR);
    if (group < 0)
        DIE("open %s: %s", group_path, strerror(errno));
    struct vfio_group_status st = { .argsz = sizeof st };
    CHECK(ioctl(group, VFIO_GROUP_GET_STATUS, &st) == 0 && (st.flags & VFIO_GROUP_FLAGS_VIABLE), "group status");
    CHECK(ioctl(container, VFIO_SET_IOMMU, type) < 0, "SET_IOMMU before a group");
    if (ioctl(group, VFIO_GROUP_SET_CONTAINER, &container) < 0)
        DIE("SET_CONTAINER: %s", strerror(errno));
    if (ioctl(container, VFIO_SET_IOMMU, type) < 0)
        DIE("SET_IOMMU: %s", strerror(errno));
    for (int d = 0; d < 32 && !name[0]; d++)        /* (which slot it is in) */
        for (int f = 0; f < 8; f++) {
            char n[16];
            snprintf(n, sizeof n, "0000:00:%02x.%d", d, f);
            int fd = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, n);
            if (fd >= 0) {
                strcpy(name, n);
                return fd;
            }
        }
    return ioctl(group, VFIO_GROUP_GET_DEVICE_FD, name);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    intx = argc > 1 && !strcmp(argv[1], "intx");
    if (find_group() < 0) {
        printf("vfiotest: ok (no device for the gate)\n");
        return 0;
    }
    CHECK(open_as_user(0) == EACCES, "uid 1000 opened root's group (%d)", open_as_user(0));
    if (type1 && remapped())            /* DMA and interrupts confined: any owner */
        CHECK(open_as_user(1) == 0, "an owner without CAP_SYS_RAWIO refused (IOMMU, remapping)");
    else
        CHECK(open_as_user(1) == EPERM, "an owner without CAP_SYS_RAWIO opened it (%s)",
              type1 ? "IOMMU, no remapping" : "no IOMMU");

    char name[16] = "";
    dev = open_device(name);
    if (dev < 0)
        DIE("GET_DEVICE_FD: %s", strerror(errno));
    CHECK(open(group_path, O_RDWR) < 0 && errno == EBUSY, "the group opened twice");

    struct vfio_device_info di = { .argsz = sizeof di };
    CHECK(ioctl(dev, VFIO_DEVICE_GET_INFO, &di) == 0 && (di.flags & VFIO_DEVICE_FLAGS_PCI) &&
          di.num_regions >= 9 && di.num_irqs >= 3, "DEVICE_GET_INFO");
    {   /* not Intel graphics: no OpRegion (the device-specific region 9) */
        struct vfio_region_info op = { .argsz = sizeof op, .index = 9 };
        char b[4];
        CHECK(di.num_regions == 9 && ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &op) < 0 && errno == EINVAL &&
              pread(dev, b, 4, (off_t)9 << 40) < 0, "no region 9 on a device that is not Intel's display");
    }
    struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    struct vfio_region_info b0 = { .argsz = sizeof b0, .index = VFIO_PCI_BAR0_REGION_INDEX };
    CHECK(ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg) == 0 && cfg.size >= 256, "config region");
    CHECK(ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &b0) == 0 && b0.size >= 0x2000 &&
          (b0.flags & VFIO_REGION_INFO_FLAG_MMAP), "BAR 0 region (size %#llx flags %#x)",
          (unsigned long long)b0.size, b0.flags);
    uint32_t id = 0;
    CHECK(pread(dev, &id, 4, (off_t)cfg.offset) == 4 && id == 0x00101b36, "config id %#x", id);
    uint16_t cmd;
    pread(dev, &cmd, 2, (off_t)cfg.offset + 4);
    cmd |= 0x6;                         /* memory space, bus master */
    CHECK(pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4) == 2, "command register");
    /* the BARs are virtual, as with Linux's vfio-pci: sizing one works
       (all ones written: its size mask read back), the device itself does
       not move (the BAR mapped below still reaches it), and the address
       written back reads as before */
    uint32_t bar0_before, ones = 0xFFFFFFFFu, mask = 0, bar0_after;
    pread(dev, &bar0_before, 4, (off_t)cfg.offset + 0x10);
    pwrite(dev, &ones, 4, (off_t)cfg.offset + 0x10);
    pread(dev, &mask, 4, (off_t)cfg.offset + 0x10);
    CHECK((mask & 0xF) == (bar0_before & 0xF) && (uint32_t)(~(mask & ~0xFu) + 1) == (uint32_t)b0.size,
          "a BAR sized (mask %#x, region %#llx)", mask, (unsigned long long)b0.size);
    pwrite(dev, &bar0_before, 4, (off_t)cfg.offset + 0x10);
    pread(dev, &bar0_after, 4, (off_t)cfg.offset + 0x10);
    CHECK(bar0_before == bar0_after, "a BAR's address written back (%#x, was %#x)", bar0_after, bar0_before);

    bar = mmap(0, b0.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)b0.offset);
    if (bar == MAP_FAILED)
        DIE("mmap BAR 0: %s", strerror(errno));
    msix_kept(dev, cfg.offset, b0.offset);
    uint64_t cap = rd64(0);
    dstrd = (uint32_t)(cap >> 32) & 0xF;
    CHECK((rd32(8) >> 16) >= 1, "NVMe version %#x", rd32(8));

    if (type1) {                        /* any memory, at addresses of our choosing */
        struct vfio_iommu_type1_info info = { .argsz = sizeof info };
        CHECK(ioctl(container, VFIO_IOMMU_GET_INFO, &info) == 0 && (info.iova_pgsizes & 4096), "IOMMU_GET_INFO");
        mem = mmap(0, 2 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m, .flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE,
                                              .vaddr = (uintptr_t)mem, .iova = IOVA, .size = 0x8000 };
        if (ioctl(container, VFIO_IOMMU_MAP_DMA, &m) < 0)
            DIE("MAP_DMA: %s", strerror(errno));
        CHECK(ioctl(container, VFIO_IOMMU_MAP_DMA, &m) < 0 && errno == EEXIST, "mapped twice");
        mem_pa = IOVA;
        /* an RMRR on the command line (tools/vfiotest.sh: intel_iommu=rmrr:..@BASE+SIZE): identity in
           the domain, the owner kept off it: no map over it, an unmap leaves it */
        char cl[1024] = "";
        int cf = open("/proc/cmdline", O_RDONLY);
        if (cf >= 0) {
            ssize_t n = read(cf, cl, sizeof cl - 1);
            cl[n > 0 ? n : 0] = 0;
            close(cf);
        }
        char *rm = strstr(cl, "rmrr:"), *at = rm ? strchr(rm, '@') : 0;
        if (at) {
            unsigned long long base = strtoull(at + 1, 0, 16);
            struct vfio_iommu_type1_dma_map r = m;
            r.iova = base;
            r.size = 0x1000;
            CHECK(ioctl(container, VFIO_IOMMU_MAP_DMA, &r) < 0 && errno == EINVAL, "MAP_DMA over the RMRR refused");
            r.iova = base - 0x1000;
            r.size = 0x2000;
            CHECK(ioctl(container, VFIO_IOMMU_MAP_DMA, &r) < 0 && errno == EINVAL, "MAP_DMA reaching into the RMRR refused");
            struct vfio_iommu_type1_dma_unmap u = { .argsz = sizeof u, .iova = base, .size = 0x1000 };
            CHECK(ioctl(container, VFIO_IOMMU_UNMAP_DMA, &u) == 0 && u.size == 0, "UNMAP_DMA of the RMRR: nothing unmapped");
        }
    } else {
        mem = mmap(0, 2 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (mem == MAP_FAILED)
            DIE("MAP_HUGETLB: %s", strerror(errno));
        CHECK(((uintptr_t)mem & ((2 << 20) - 1)) == 0, "huge memory not aligned");
        mem_pa = pa_of(mem);
        CHECK(mem_pa && (mem_pa & ((2 << 20) - 1)) == 0, "huge memory at %#llx", (unsigned long long)mem_pa);
        for (int off = 4096; off < 2 << 20; off += 0x40000)
            CHECK(pa_of(mem + off) == mem_pa + (uint64_t)off, "not contiguous at %#x", off);
    }

    struct vfio_irq_info ii = { .argsz = sizeof ii, .index = VFIO_PCI_MSIX_IRQ_INDEX };
    CHECK(ioctl(dev, VFIO_DEVICE_GET_IRQ_INFO, &ii) == 0 &&
          ((intx && ii.count == 0) ||        /* (a machine without message interrupts) */
           (ii.count >= 2 && (ii.flags & VFIO_IRQ_INFO_EVENTFD))),
          "MSI-X irq info (count %u)", ii.count);
    ev_admin = eventfd(0, EFD_NONBLOCK);
    ev_io = eventfd(0, EFD_NONBLOCK);
    if (intx) {                         /* one line for both queues */
        struct vfio_irq_info li = { .argsz = sizeof li, .index = VFIO_PCI_INTX_IRQ_INDEX };
        CHECK(ioctl(dev, VFIO_DEVICE_GET_IRQ_INFO, &li) == 0 && li.count == 1 &&
              (li.flags & (VFIO_IRQ_INFO_MASKABLE | VFIO_IRQ_INFO_AUTOMASKED)) ==
              (VFIO_IRQ_INFO_MASKABLE | VFIO_IRQ_INFO_AUTOMASKED), "INTx info (count %u flags %#x)", li.count, li.flags);
        close(ev_io);
        ev_io = ev_admin;
        struct vfio_irq_set none = { .argsz = sizeof none, .flags = VFIO_IRQ_SET_DATA_EVENTFD |
                                     VFIO_IRQ_SET_ACTION_TRIGGER, .index = VFIO_PCI_INTX_IRQ_INDEX,
                                     .start = 0, .count = 0 };
        CHECK(ioctl(dev, VFIO_DEVICE_SET_IRQS, &none) == -1 && errno == EINVAL,
              "INTx eventfd with no descriptor refused");  /* (one was read unset: the second audit) */
        set_irq(VFIO_PCI_INTX_IRQ_INDEX, 0, ev_admin);
    } else {
        set_irq(VFIO_PCI_MSIX_IRQ_INDEX, 0, ev_admin);
        set_irq(VFIO_PCI_MSIX_IRQ_INDEX, 1, ev_io);
    }

    /* the controller: off, its admin queue, on */
    wr32(0x14, 0);
    if (wait_ready(0) < 0)
        DIE("controller would not stop");
    wr32(0x24, (QLEN - 1) << 16 | (QLEN - 1));
    wr64(0x28, mem_pa + ASQ);
    wr64(0x30, mem_pa + ACQ);
    wr32(0x14, 1 | 6 << 16 | 4 << 20);  /* on; 64-byte commands, 16-byte completions */
    if (wait_ready(1) < 0)
        DIE("controller would not start (csts %#x)", rd32(0x1C));

    uint32_t c[16];
    memset(c, 0, sizeof c);             /* identify the controller */
    c[0] = 0x06 | 1 << 16;
    prp1(c, mem_pa + IDBUF);
    c[10] = 1;
    CHECK(command(0, c) == 0, "identify");
    char model[41];
    memcpy(model, mem + IDBUF + 24, 40);
    model[40] = 0;
    CHECK(strstr(model, "QEMU") != 0, "model '%s'", model);

    memset(c, 0, sizeof c);             /* I/O completion queue 1, vector 1 */
    c[0] = 0x05 | 2 << 16;
    prp1(c, mem_pa + IOCQ);
    c[10] = (QLEN - 1) << 16 | 1;
    c[11] = (intx ? 0 : 1) << 16 | 2 | 1;   /* (without MSI-X there is only vector 0) */
    CHECK(command(0, c) == 0, "create I/O completion queue");
    memset(c, 0, sizeof c);             /* I/O submission queue 1 */
    c[0] = 0x01 | 3 << 16;
    prp1(c, mem_pa + IOSQ);
    c[10] = (QLEN - 1) << 16 | 1;
    c[11] = 1 << 16 | 1;
    CHECK(command(0, c) == 0, "create I/O submission queue");

    memset(c, 0, sizeof c);             /* read block 0 of namespace 1 */
    c[0] = 0x02 | 4 << 16;
    c[1] = 1;
    prp1(c, mem_pa + DATA);
    CHECK(command(1, c) == 0, "read");
    CHECK(memcmp(mem + DATA, "RAINYDAY-VFIO-TEST", 18) == 0, "block 0: '%.18s'", (char *)(mem + DATA));

    if (type1) {                        /* confined: it may not write a page mapped only for reading, */
        uint8_t *ro = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memset(ro, 0xAA, 4096);
        struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m, .flags = VFIO_DMA_MAP_FLAG_READ,
                                              .vaddr = (uintptr_t)ro, .iova = 0x200000, .size = 4096 };
        CHECK(ioctl(container, VFIO_IOMMU_MAP_DMA, &m) == 0, "MAP_DMA read-only: %s", strerror(errno));
        memset(c, 0, sizeof c);
        c[0] = 0x02 | 5 << 16;
        c[1] = 1;
        prp1(c, 0x200000);
        int st = command(1, c);         /* (QEMU's NVMe reports success anyway: the memory is the proof) */
        int same = 1;
        for (int i = 0; i < 4096; i++)
            same &= ro[i] == 0xAA;
        CHECK(same, "read-only memory changed by the device (status %#x)", st);
        memset(c, 0, sizeof c);         /* nor anything not mapped */
        c[0] = 0x02 | 6 << 16;
        c[1] = 1;
        prp1(c, 0x40000000);
        command(1, c);                  /* (blocked: the kernel logs it) */
        /* nor memory this process has but did not map for it: a page's
           physical address used as the bus address (what would land there
           without an IOMMU) leaves the page as it was (0039) */
        uint8_t *victim = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memset(victim, 0x55, 4096);
        memset(c, 0, sizeof c);
        c[0] = 0x02 | 8 << 16;
        c[1] = 1;
        prp1(c, pa_of(victim));
        command(1, c);
        int untouched = 1;
        for (int i = 0; i < 4096; i++)
            untouched &= victim[i] == 0x55;
        CHECK(untouched, "the device wrote a page not mapped for it (at its physical address)");
        munmap(victim, 4096);
        char *log = malloc(1 << 20);
        int n = log ? klogctl(3, log, (1 << 20) - 1) : -1;    /* SYSLOG_ACTION_READ_ALL */
        if (n > 0 && (log[n] = 0, strstr(log, "interrupt remapping on"))) {
            /* a forged interrupt: a remappable message (format bit 4) with
               handle 33, the keyboard's I/O APIC entry, which is not ours */
            memset(c, 0, sizeof c);
            c[0] = 0x02 | 7 << 16;
            c[1] = 1;
            prp1(c, 0xFEE00000u | 33u << 5 | 1u << 4);
            command(1, c);
            const char *want = "iommu: blocked an interrupt";
            int seen = 0;
            for (int t = 0; t < 20 && !seen; t++) {
                n = klogctl(3, log, (1 << 20) - 1);
                seen = n > 0 && (log[n] = 0, strstr(log, want) != 0);
                if (!seen)
                    usleep(50000);
            }
            CHECK(seen, "a forged interrupt was not refused");
            if (seen)
                printf("vfiotest: a forged interrupt was refused\n");
        }
        free(log);
#if defined __aarch64__ || defined __riscv
        /* the page the device's own interrupt messages are written to: the kernel's */
        m = (struct vfio_iommu_type1_dma_map){ .argsz = sizeof m, .flags = VFIO_DMA_MAP_FLAG_READ, .vaddr = (uintptr_t)ro,
                                               .iova = 0x8000000, .size = 4096 };
        CHECK(ioctl(container, VFIO_IOMMU_MAP_DMA, &m) == -1 && errno == EINVAL, "MAP_DMA over the interrupt window");
        struct vfio_iommu_type1_dma_unmap w = { .argsz = sizeof w, .iova = 0x8000000, .size = 4096 };
        CHECK(ioctl(container, VFIO_IOMMU_UNMAP_DMA, &w) == 0 && w.size == 0, "UNMAP_DMA of the interrupt window (%llu)",
              (unsigned long long)w.size);
#endif
        struct vfio_iommu_type1_dma_unmap u = { .argsz = sizeof u, .iova = 0x200000, .size = 4096 };
        CHECK(ioctl(container, VFIO_IOMMU_UNMAP_DMA, &u) == 0 && u.size == 4096, "UNMAP_DMA (%llu)",
              (unsigned long long)u.size);
    {
        struct vfio_iommu_type1_dma_unmap huge = { .argsz = sizeof huge, .iova = 0, .size = -4096ULL };
        CHECK(ioctl(container, VFIO_IOMMU_UNMAP_DMA, &huge) == -1 && errno == EINVAL,
              "UNMAP_DMA past the IOVA space refused");  /* (a 2^52-page walk: the second audit) */
    }
    }

    /* what the kernel keeps of the configuration space (0035) */
    uint8_t c256[256];
    CHECK(pread(dev, c256, 256, (off_t)cfg.offset) == 256, "config space read");
    int pm = 0, exp = 0;
    for (int at = c256[0x34], i = 0; at && i < 48; at = c256[at + 1], i++) {
        if (c256[at] == 0x01)
            pm = at;
        if (c256[at] == 0x10)
            exp = at;
    }
    uint32_t bar0_phys = phys32(name, 0x10);
    pread(dev, &cmd, 2, (off_t)cfg.offset + 4);
    uint16_t w = (uint16_t)(cmd & ~0x400);          /* INTx disable: cleared */
    pwrite(dev, &w, 2, (off_t)cfg.offset + 4);
    uint16_t r = 0;
    pread(dev, &r, 2, (off_t)cfg.offset + 4);
    CHECK(!(r & 0x400), "INTx disable as written: %#x", r);
    if (!intx)                          /* (with its line on, the owner's to unmask) */
        CHECK(phys32(name, 4) & 0x400, "the owner cleared the device's INTx disable (%#x)", phys32(name, 4));
    w = (uint16_t)(cmd | 0x400);
    pwrite(dev, &w, 2, (off_t)cfg.offset + 4);
    pread(dev, &r, 2, (off_t)cfg.offset + 4);
    CHECK(r & 0x400, "INTx disable set: %#x", r);
    CHECK(phys32(name, 4) & 0x400, "INTx disable set: the device's %#x", phys32(name, 4));
    pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4);
    if (pm) {                           /* D3hot: the owner's view only */
        uint16_t pmcsr, d3, back = 0;
        pread(dev, &pmcsr, 2, (off_t)cfg.offset + pm + 4);
        d3 = (uint16_t)((pmcsr & ~3) | 3);
        pwrite(dev, &d3, 2, (off_t)cfg.offset + pm + 4);
        pread(dev, &back, 2, (off_t)cfg.offset + pm + 4);
        CHECK((back & 3) == 3, "the power state as written: %#x", back);
        CHECK((phys32(name, pm + 4) & 3) == 0, "the device put in D3 (%#x)", phys32(name, pm + 4));
        CHECK((rd32(8) >> 16) >= 1, "its registers gone in D3 (version %#x)", rd32(8));
        d3 = (uint16_t)(pmcsr & ~3);
        pwrite(dev, &d3, 2, (off_t)cfg.offset + pm + 4);
    } else {
        printf("vfiotest: (no power management capability: D3 not checked)\n");
    }
    if (exp) {                          /* Max Payload/Read Request Size, phantom functions: virtual */
        uint16_t dc, want, back = 0;
        uint32_t phys = phys32(name, exp + 8) & 0x72E0;
        pread(dev, &dc, 2, (off_t)cfg.offset + exp + 8);
        want = (uint16_t)((dc & ~0x72E0) | (5u << 5) | (1u << 9) | (5u << 12));
        pwrite(dev, &want, 2, (off_t)cfg.offset + exp + 8);
        pread(dev, &back, 2, (off_t)cfg.offset + exp + 8);
        CHECK((back & 0x72E0) == (want & 0x72E0), "Device Control as written: %#x", back);
        CHECK((phys32(name, exp + 8) & 0x72E0) == phys, "the device's payload sizes set by the owner (%#x, was %#x)",
              phys32(name, exp + 8) & 0x72E0, phys);
        pwrite(dev, &dc, 2, (off_t)cfg.offset + exp + 8);
    }
    if (exp && (c256[exp + 4] | c256[exp + 5] << 8 | c256[exp + 6] << 16 | (uint32_t)c256[exp + 7] << 24) & 1u << 28) {
        uint16_t devctl;                /* an FLR through Device Control: the kernel's reset */
        pread(dev, &devctl, 2, (off_t)cfg.offset + exp + 8);
        devctl |= 0x8000;
        pwrite(dev, &devctl, 2, (off_t)cfg.offset + exp + 8);
        CHECK(phys32(name, 0x10) == bar0_phys, "BAR 0 after the owner's FLR: %#x (was %#x)",
              phys32(name, 0x10), bar0_phys);
        pread(dev, &cmd, 2, (off_t)cfg.offset + 4);
        cmd |= 2;
        pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4);
        CHECK((rd32(8) >> 16) >= 1 && (rd32(0x14) & 1) == 0, "after the owner's FLR: version %#x CC %#x",
              rd32(8), rd32(0x14));
        wr32(0x14, 1 | 6 << 16 | 4 << 20);              /* (on again: reset by the next) */
        wait_ready(1);
        CHECK(ioctl(dev, VFIO_DEVICE_RESET) == 0, "VFIO_DEVICE_RESET: %s", strerror(errno));
        CHECK(phys32(name, 0x10) == bar0_phys, "BAR 0 after VFIO_DEVICE_RESET: %#x (was %#x)",
              phys32(name, 0x10), bar0_phys);
        pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4);
        CHECK((rd32(8) >> 16) >= 1 && (rd32(0x14) & 1) == 0, "after VFIO_DEVICE_RESET: version %#x CC %#x",
              rd32(8), rd32(0x14));
    } else {
        printf("vfiotest: (no function-level reset: FLR not checked)\n");
    }

    /* MSI-X off; give it back */
    struct vfio_irq_set off = { .argsz = sizeof off, .flags = VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_TRIGGER,
                                .index = intx ? VFIO_PCI_INTX_IRQ_INDEX : VFIO_PCI_MSIX_IRQ_INDEX };
    CHECK(ioctl(dev, VFIO_DEVICE_SET_IRQS, &off) == 0, "interrupts off");
    munmap((void *)bar, b0.size);
    close(dev);
    close(group);
    close(container);

    /* again: it is free, and was reset (the controller is off) */
    char again[16];
    strcpy(again, name);
    dev = open_device(again);
    CHECK(dev >= 0, "the device again: %s", strerror(errno));
    if (dev >= 0) {
        pread(dev, &cmd, 2, (off_t)cfg.offset + 4);
        CHECK((cmd & 6) == 0, "bus mastering left on (%#x)", cmd);
        cmd |= 2;
        pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4);
        bar = mmap(0, b0.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)b0.offset);
        CHECK(bar != MAP_FAILED && (rd32(8) >> 16) >= 1, "its registers gone after the reset (version %#x)", rd32(8));
        CHECK(bar != MAP_FAILED && (rd32(0x14) & 1) == 0, "not reset: CC %#x", rd32(0x14));
        if (bar != MAP_FAILED)
            munmap((void *)bar, b0.size);   /* (a mapping keeps the device its driver's) */
        close(dev);
        close(group);
        close(container);
    }
    /* the device is its driver's while it is mapped, or while its
       descriptor is open: until both are gone the group does not open
       for anyone else (0053) */
    strcpy(again, name);
    dev = open_device(again);
    if (dev >= 0) {
        volatile uint8_t *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)b0.offset);
        CHECK(m != MAP_FAILED, "BAR 0 mapped again");
        close(group);                   /* the group alone: its device still open */
        int g2 = open(group_path, O_RDWR);
        CHECK(g2 < 0 && errno == EBUSY, "the group opened while its device was still open");
        if (g2 >= 0)
            close(g2);
        close(dev);                     /* the descriptors gone, the mapping left */
        close(container);
        g2 = open(group_path, O_RDWR);
        CHECK(g2 < 0 && errno == EBUSY, "the group opened while its BAR was still mapped");
        if (g2 >= 0)
            close(g2);
        if (m != MAP_FAILED)
            munmap((void *)m, 4096);
        g2 = open(group_path, O_RDWR);
        CHECK(g2 >= 0, "the group after the mapping went: %s", strerror(errno));
        if (g2 >= 0)
            close(g2);
    }
    /* a driver killed with its device busy: the device is quiet after
       (bus mastering off in the device itself) and free again (0039) */
    int ready[2];
    if (pipe(ready) == 0) {
        pid_t kid = fork();
        if (kid == 0) {
            close(ready[0]);
            strcpy(again, name);
            int d = open_device(again);
            uint16_t on = 0;
            if (d >= 0 && pread(d, &on, 2, (off_t)cfg.offset + 4) == 2) {
                on |= 6;                /* memory space and bus mastering */
                pwrite(d, &on, 2, (off_t)cfg.offset + 4);
            }
            write(ready[1], d >= 0 ? "y" : "n", 1);
            for (;;)
                pause();
        }
        close(ready[1]);
        char got = 'n';
        read(ready[0], &got, 1);
        close(ready[0]);
        CHECK(got == 'y', "the child did not get the device");
        if (got == 'y')
            CHECK(phys32(name, 4) & 4, "bus mastering not on in the child (%#x)", phys32(name, 4));
        kill(kid, SIGKILL);
        waitpid(kid, 0, 0);
        CHECK(!(phys32(name, 4) & 4), "bus mastering left on after the driver was killed (%#x)", phys32(name, 4));
        strcpy(again, name);
        dev = open_device(again);
        CHECK(dev >= 0, "the device after its driver was killed: %s", strerror(errno));
        if (dev >= 0) {
            close(dev);
            close(group);
            close(container);
        }
    }
    for (int i = 39; i >= 0 && model[i] == ' '; i--)
        model[i] = 0;
    if (!fails)
        printf("vfiotest: ok (%s, %s, %s%s)\n", name, model, type1 ? "IOMMU" : "no IOMMU", intx ? ", INTx" : "");
    return fails != 0;
}
