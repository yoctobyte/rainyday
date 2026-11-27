/* gatepm: system sleep with a driver in user space (rainyday/vfio_pm.h,
   ticket 0067). A minimal NVMe driver through the device gate (the
   controller kept for it: vfio-pci.ids=1b36:0010; type1 with an IOMMU,
   else no-IOMMU mode with huge pages), as tools/s3test.sh GATE=1 runs it:
     gatepm run     reads block 0 (the host's "RAINYDAY-GATE-PM"), says it
                    handles sleep, then serves the kernel's events: on
                    SUSPEND the controller shut down normally and the
                    answer given; on RESUME (slept: the controller found
                    reset) set up again from scratch, block 0 read again,
                    the answer given. Each resume counted in
                    /tmp/gatepm.resumed.
     gatepm noack   says it handles sleep, then never answers: the suspend
                    is called off after pm_freeze_timeout, and the driver
                    is told RESUME without SLEPT (its device as it left it:
                    block 0 still reads). Writes /tmp/gatepm.calledoff.
     gatepm plain   opens the device and does not say: suspend is refused.
   Each writes /tmp/gatepm.ready once set up, and runs until killed. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <rainyday/vfio_pm.h>

#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif

#define SAY(...) do { printf("gatepm: " __VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define DIE(...) do { SAY("FAIL " __VA_ARGS__); exit(1); } while (0)
static int fail(const char *m) { SAY("FAIL %s", m); return -1; }

static int type1, container, group, dev, ev_admin, ev_io;
static volatile uint8_t *bar;
static uint8_t *mem;
static uint64_t mem_pa;
static uint32_t dstrd;

static uint32_t rd32(int off) { return *(volatile uint32_t *)(bar + off); }
static void wr32(int off, uint32_t v) { *(volatile uint32_t *)(bar + off) = v; }
static void wr64(int off, uint64_t v) { wr32(off, (uint32_t)v); wr32(off + 4, (uint32_t)(v >> 32)); }

static uint64_t pa_of(void *va)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    uint64_t e = 0;
    if (fd < 0 || pread(fd, &e, 8, (uint64_t)(uintptr_t)va / 4096 * 8) != 8 || !(e >> 63 & 1))
        DIE("pagemap");
    close(fd);
    return (e & ((1ULL << 55) - 1)) * 4096 + ((uintptr_t)va & 4095);
}

#define ASQ  0x0000
#define ACQ  0x1000
#define IOSQ 0x2000
#define IOCQ 0x3000
#define DATA 0x4000
#define QLEN 16

static int sq_tail[2], cq_head[2], phase[2];

static void doorbell(int qid, int cq, uint32_t v) { wr32(0x1000 + (2 * qid + cq) * (4 << dstrd), v); }

static int command(int qid, uint32_t *c)
{
    uint8_t *sq = mem + (qid ? IOSQ : ASQ), *cq = mem + (qid ? IOCQ : ACQ);
    int ev = qid ? ev_io : ev_admin;
    memcpy(sq + 64 * sq_tail[qid], c, 64);
    sq_tail[qid] = (sq_tail[qid] + 1) % QLEN;
    __sync_synchronize();
    doorbell(qid, 0, (uint32_t)sq_tail[qid]);
    struct pollfd p = { ev, POLLIN, 0 };
    if (poll(&p, 1, 3000) != 1) {
        SAY("FAIL no interrupt for queue %d (csts %#x)", qid, rd32(0x1C));
        return -1;
    }
    uint64_t n;
    if (read(ev, &n, 8) != 8)
        return -1;
    volatile uint32_t *e = (volatile uint32_t *)(cq + 16 * cq_head[qid]);
    if (((e[3] >> 16) & 1) != (uint32_t)phase[qid]) {
        SAY("FAIL an interrupt but no completion on queue %d", qid);
        return -1;
    }
    int status = (int)(e[3] >> 17);
    if (++cq_head[qid] == QLEN) {
        cq_head[qid] = 0;
        phase[qid] ^= 1;
    }
    doorbell(qid, 1, (uint32_t)cq_head[qid]);
    return status;
}

static int wait_csts(uint32_t mask, uint32_t want)
{
    for (int i = 0; i < 3000; i++) {
        if ((rd32(0x1C) & mask) == want)
            return 0;
        usleep(1000);
    }
    return -1;
}

/* the controller from scratch: off, admin queue, on, the I/O pair */
static int bring_up(void)
{
    memset(mem, 0, DATA + 4096);
    memset(sq_tail, 0, sizeof sq_tail);
    memset(cq_head, 0, sizeof cq_head);
    phase[0] = phase[1] = 1;
    wr32(0x14, 0);
    if (wait_csts(1, 0) < 0)
        return fail("the controller would not stop");
    wr32(0x24, (QLEN - 1) << 16 | (QLEN - 1));
    wr64(0x28, mem_pa + ASQ);
    wr64(0x30, mem_pa + ACQ);
    wr32(0x14, 1 | 6 << 16 | 4 << 20);
    if (wait_csts(1, 1) < 0)
        return fail("the controller would not start");
    uint32_t c[16] = { 0 };
    c[0] = 0x05 | 1 << 16;              /* I/O completion queue 1, vector 1 */
    memcpy(&c[6], &(uint64_t){ mem_pa + IOCQ }, 8);
    c[10] = (QLEN - 1) << 16 | 1;
    c[11] = 1 << 16 | 2 | 1;
    if (command(0, c) != 0)
        return fail("create I/O completion queue");
    memset(c, 0, sizeof c);
    c[0] = 0x01 | 2 << 16;
    memcpy(&c[6], &(uint64_t){ mem_pa + IOSQ }, 8);
    c[10] = (QLEN - 1) << 16 | 1;
    c[11] = 1 << 16 | 1;
    if (command(0, c) != 0)
        return fail("create I/O submission queue");
    return 0;
}

static int read_block0(void)
{
    uint32_t c[16] = { 0 };
    memset(mem + DATA, 0, 4096);
    c[0] = 0x02 | 3 << 16;
    c[1] = 1;
    memcpy(&c[6], &(uint64_t){ mem_pa + DATA }, 8);
    if (command(1, c) != 0)
        return fail("read");
    if (memcmp(mem + DATA, "RAINYDAY-GATE-PM", 16))
        return fail("block 0 not as written");
    return 0;
}

/* the normal shutdown notification (CC.SHN 01), until CSTS.SHST says done */
static int shut_down(void)
{
    wr32(0x14, (rd32(0x14) & ~(3u << 14)) | 1u << 14);
    return wait_csts(3u << 2, 2u << 2);
}

static void set_irq(int vec, int fd)
{
    char buf[sizeof(struct vfio_irq_set) + 4];
    struct vfio_irq_set *s = (struct vfio_irq_set *)buf;
    s->argsz = sizeof buf;
    s->flags = VFIO_IRQ_SET_DATA_EVENTFD | VFIO_IRQ_SET_ACTION_TRIGGER;
    s->index = VFIO_PCI_MSIX_IRQ_INDEX;
    s->start = (uint32_t)vec;
    s->count = 1;
    memcpy(s->data, &fd, 4);
    if (ioctl(dev, VFIO_DEVICE_SET_IRQS, s) < 0)
        DIE("SET_IRQS %d: %s", vec, strerror(errno));
}

static void open_gate(void)
{
    char gp[300] = "";
    DIR *d = opendir("/dev/vfio");
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (!strncmp(e->d_name, "noiommu-", 8) || (e->d_name[0] >= '0' && e->d_name[0] <= '9')) {
            type1 = e->d_name[0] != 'n';
            snprintf(gp, sizeof gp, "/dev/vfio/%s", e->d_name);
            break;
        }
    if (d)
        closedir(d);
    if (!gp[0])
        DIE("no gated device");
    container = open("/dev/vfio/vfio", O_RDWR);
    group = open(gp, O_RDWR);
    int type = type1 ? VFIO_TYPE1v2_IOMMU : VFIO_NOIOMMU_IOMMU;
    if (container < 0 || group < 0 || ioctl(group, VFIO_GROUP_SET_CONTAINER, &container) < 0 ||
        ioctl(container, VFIO_SET_IOMMU, type) < 0)
        DIE("the container: %s", strerror(errno));
    dev = -1;
    for (int s = 0; s < 32 && dev < 0; s++)
        for (int f = 0; f < 8 && dev < 0; f++) {
            char n[16];
            snprintf(n, sizeof n, "0000:00:%02x.%d", s, f);
            dev = ioctl(group, VFIO_GROUP_GET_DEVICE_FD, n);
        }
    if (dev < 0)
        DIE("GET_DEVICE_FD: %s", strerror(errno));
    struct vfio_region_info cfg = { .argsz = sizeof cfg, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    struct vfio_region_info b0 = { .argsz = sizeof b0, .index = VFIO_PCI_BAR0_REGION_INDEX };
    if (ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &cfg) < 0 || ioctl(dev, VFIO_DEVICE_GET_REGION_INFO, &b0) < 0)
        DIE("region info");
    uint16_t cmd;
    if (pread(dev, &cmd, 2, (off_t)cfg.offset + 4) != 2)
        DIE("config read");
    cmd |= 0x6;
    if (pwrite(dev, &cmd, 2, (off_t)cfg.offset + 4) != 2)
        DIE("config write");
    bar = mmap(0, b0.size, PROT_READ | PROT_WRITE, MAP_SHARED, dev, (off_t)b0.offset);
    if (bar == MAP_FAILED)
        DIE("mmap BAR 0");
    dstrd = (uint32_t)(((uint64_t)rd32(4) << 32 | rd32(0)) >> 32) & 0xF;
    if (type1) {
        mem = mmap(0, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memset(mem, 0, 1 << 16);
        struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m, .flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE,
                                              .vaddr = (uintptr_t)mem, .iova = 0x100000, .size = 1 << 16 };
        if (ioctl(container, VFIO_IOMMU_MAP_DMA, &m) < 0)
            DIE("MAP_DMA: %s", strerror(errno));
        mem_pa = 0x100000;
    } else {
        mem = mmap(0, 2 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (mem == MAP_FAILED)
            DIE("MAP_HUGETLB: %s", strerror(errno));
        memset(mem, 0, 1 << 16);
        mem_pa = pa_of(mem);
    }
    ev_admin = eventfd(0, EFD_NONBLOCK);
    ev_io = eventfd(0, EFD_NONBLOCK);
    set_irq(0, ev_admin);
    set_irq(1, ev_io);
}

static void mark(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static int pm_get(struct rainyday_vfio_pm *p)
{
    memset(p, 0, sizeof *p);
    p->argsz = sizeof *p;
    return ioctl(dev, RAINYDAY_VFIO_PM_GET, p);
}

static int pm_ack(uint64_t seq)
{
    struct rainyday_vfio_pm p = { .argsz = sizeof p, .seq = seq };
    return ioctl(dev, RAINYDAY_VFIO_PM_ACK, &p);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "run";
    setvbuf(stdout, 0, _IONBF, 0);
    open_gate();
    if (bring_up() < 0 || read_block0() < 0)
        DIE("the first set-up");
    if (!strcmp(mode, "plain")) {
        mark("/tmp/gatepm.ready", "plain\n");
        SAY("plain: open, not handling sleep");
        for (;;)
            pause();
    }
    int pmfd = eventfd(0, EFD_NONBLOCK);
    struct rainyday_vfio_pm p = { .argsz = sizeof p, .eventfd = 12345 };
    if (ioctl(dev, RAINYDAY_VFIO_PM_SET, &p) == 0 || errno != EINVAL)
        DIE("PM_SET with a bad fd taken");
    if (pm_ack(0) == 0 || errno != ESTALE)
        DIE("an ACK with nothing asked taken (%s)", strerror(errno));
    p.eventfd = pmfd;
    if (ioctl(dev, RAINYDAY_VFIO_PM_SET, &p) < 0)
        DIE("PM_SET: %s", strerror(errno));
    mark("/tmp/gatepm.ready", mode);
    SAY("%s: ready (%s)", mode, type1 ? "type1" : "no-IOMMU");
    int resumed = 0, suspended = 0;
    for (;;) {
        struct pollfd pf = { pmfd, POLLIN, 0 };
        if (poll(&pf, 1, -1) < 1)
            continue;
        uint64_t n;
        if (read(pmfd, &n, 8) != 8)
            continue;
        if (pm_get(&p) < 0)
            DIE("PM_GET: %s", strerror(errno));
        if (p.event == RAINYDAY_VFIO_PM_SUSPEND) {
            suspended++;
            if (!strcmp(mode, "noack")) {
                SAY("noack: SUSPEND %llu, not answering", (unsigned long long)p.seq);
                continue;
            }
            if (shut_down() < 0)
                SAY("FAIL the controller did not finish its shutdown (csts %#x)", rd32(0x1C));
            if (pm_ack(p.seq + 1) == 0 || errno != ESTALE)
                SAY("FAIL an ACK of the wrong event taken");
            if (pm_ack(p.seq) < 0)
                DIE("ACK: %s", strerror(errno));
            SAY("SUSPEND %llu: shut down, answered", (unsigned long long)p.seq);
        } else if (p.event == RAINYDAY_VFIO_PM_RESUME) {
            int slept = (p.flags & RAINYDAY_VFIO_PM_SLEPT) != 0;
            uint32_t csts = rd32(0x1C), cc = rd32(0x14);
            SAY("RESUME %llu: %s (cc %#x csts %#x)", (unsigned long long)p.seq, slept ? "slept" : "called off",
                cc, csts);
            if (!strcmp(mode, "noack")) {
                if (slept || !suspended)
                    DIE("noack: a sleep with an unanswered SUSPEND");
                if (read_block0() < 0)
                    DIE("noack: the device lost after the call-off");
                pm_ack(p.seq);
                mark("/tmp/gatepm.calledoff", "ok\n");
                SAY("noack: called off, the device as it was");
                continue;
            }
            if (slept && (cc & 1))
                SAY("FAIL slept, yet the controller still enabled (no reset?)");
            if (bring_up() < 0 || read_block0() < 0)
                DIE("set up again after RESUME");
            pm_ack(p.seq);
            char t[16];
            snprintf(t, sizeof t, "%d\n", ++resumed);
            mark("/tmp/gatepm.resumed", t);
            SAY("resumed %d: set up again, block 0 read", resumed);
        }
    }
}
