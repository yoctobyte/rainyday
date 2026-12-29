/* vfiodev_test: the vfiodev library checked on a gated NVMe controller,
   after a first driver holding it was killed (SIGKILL)
   (vfio-pci.ids=1b36:0010): DMA memory aligned and within its boundary,
   bus addresses that the device uses, a BAR found by its physical
   address, an MSI-X/MSI eventfd; it identifies the controller and reads
   block 0 ("RAINYDAY-VFIO-TEST" from the host). Works with and without an
   IOMMU, on Rainyday and on Linux. */
#include "vfiodev.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("vfiodev_test: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static volatile uint8_t *regs;
static struct vfiodev *d;
static int ev;

static uint32_t rd(int o) { return *(volatile uint32_t *)(regs + o); }
static void wr(int o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }
static void wr64(int o, uint64_t v) { wr(o, (uint32_t)v); wr(o + 4, (uint32_t)(v >> 32)); }

struct queue {
    uint8_t *sq, *cq;
    uint64_t sq_bus, cq_bus;
    int tail, head, phase, qid;
};

static int submit(struct queue *q, const uint32_t *c, uint32_t dstrd)
{
    memcpy(q->sq + 64 * q->tail, c, 64);
    q->tail = (q->tail + 1) % 16;
    __sync_synchronize();
    wr(0x1000 + (2 * q->qid) * (4 << dstrd), (uint32_t)q->tail);
    struct pollfd p = { ev, POLLIN, 0 };
    for (int tries = 0; tries < 30; tries++) {
        volatile uint32_t *e = (volatile uint32_t *)(q->cq + 16 * q->head);
        if (((e[3] >> 16) & 1) == (uint32_t)q->phase) {
            int st = (int)(e[3] >> 17);
            if (++q->head == 16) {
                q->head = 0;
                q->phase ^= 1;
            }
            wr(0x1000 + (2 * q->qid + 1) * (4 << dstrd), (uint32_t)q->head);
            return st;
        }
        if (poll(&p, 1, 100) == 1) {
            uint64_t n;
            if (read(ev, &n, 8) != 8)
                break;
            vfiodev_irq_done(d, 0);     /* (the line: unmasked again) */
        }
    }
    return -1;
}

static void new_queue(struct queue *q, int qid)
{
    memset(q, 0, sizeof *q);
    q->qid = qid;
    q->phase = 1;
    q->sq = vfiodev_dma_alloc(d, 16 * 64, 4096, 0, &q->sq_bus);
    q->cq = vfiodev_dma_alloc(d, 16 * 16, 4096, 0, &q->cq_bus);
    CHECK(q->sq && q->cq && !(q->sq_bus & 4095) && !(q->cq_bus & 4095), "queue memory");
}

/* a driver killed while it holds the device: the kernel takes it back */
static int killed_driver(void)
{
    int ready[2];
    if (pipe(ready) < 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        struct vfiodev *k = vfiodev_open(0, 0, 0);
        uint64_t b;
        if (k && vfiodev_irq(k, 0) >= 0 && vfiodev_dma_alloc(k, 4096, 4096, 0, &b) && vfiodev_bar(k, 0, 0))
            if (write(ready[1], "y", 1) == 1)
                for (;;)
                    pause();
        _exit(1);
    }
    char c = 0;
    close(ready[1]);
    int got = read(ready[0], &c, 1) == 1 && c == 'y';
    kill(pid, SIGKILL);
    waitpid(pid, 0, 0);
    close(ready[0]);
    return got ? 0 : -1;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    const char *why = "";
    int k = killed_driver();
    d = vfiodev_open(0, 0, &why);
    if (d)
        CHECK(k == 0, "the first driver could not take the device");
    if (!d) {
        printf("vfiodev_test: ok (no device: %s: %s)\n", why, strerror(errno));
        return 0;
    }
    uint64_t size;
    regs = vfiodev_bar(d, 0, &size);
    CHECK(regs && size >= 0x2000, "BAR 0");
    uint32_t lo = vfiodev_cfg_read32(d, 0x10);
    uint64_t off = 1;
    CHECK(vfiodev_bar_of(d, (lo & ~0xFu) + 0x1000, &off) == 0 && off == 0x1000, "BAR by address");
    CHECK(vfiodev_cfg_read32(d, 0) == 0x00101b36, "config id");
    CHECK((vfiodev_cfg_read32(d, 4) & 6) == 2, "decoding on, bus mastering off after open");

    /* the allocator: alignment and boundaries */
    for (int i = 0; i < 40; i++) {
        uint64_t bus;
        void *p = vfiodev_dma_alloc(d, 200 + 37 * (size_t)i, 64, 4096, &bus);
        CHECK(p && !(bus & 63) && bus / 4096 == (bus + 200 + 37 * (uint64_t)i - 1) / 4096, "small %d", i);
        CHECK(vfiodev_dma_bus(d, p) == bus && vfiodev_dma_bus(d, (char *)p + 5) == bus + 5, "bus of va %d", i);
    }
    uint64_t bbus;
    void *big = vfiodev_dma_alloc(d, 64 << 10, 64 << 10, 64 << 10, &bbus);
    CHECK(big && !(bbus & 0xFFFF), "64 KiB aligned");
    vfiodev_dma_free(d, big, 64 << 10);
    void *again = vfiodev_dma_alloc(d, 64 << 10, 64 << 10, 64 << 10, &bbus);
    CHECK(again == big, "freed memory reused");

    ev = vfiodev_irq(d, 0);
    CHECK(ev >= 0, "interrupt 0");
    uint32_t dstrd = (uint32_t)(((uint64_t)rd(4) << 32 | rd(0)) >> 32) & 0xF;
    struct queue a, io;
    new_queue(&a, 0);
    new_queue(&io, 1);
    wr(0x14, 0);
    for (int i = 0; i < 2000 && (rd(0x1C) & 1); i++)
        usleep(1000);
    vfiodev_bus_master(d, 1);           /* (the controller disabled: now its DMA) */
    CHECK(vfiodev_cfg_read32(d, 4) & 4, "bus mastering on");
    wr(0x24, 15 << 16 | 15);
    wr64(0x28, a.sq_bus);
    wr64(0x30, a.cq_bus);
    wr(0x14, 1 | 6 << 16 | 4 << 20);
    for (int i = 0; i < 2000 && !(rd(0x1C) & 1); i++)
        usleep(1000);
    CHECK(rd(0x1C) & 1, "controller on");

    uint64_t idb, datab;
    uint8_t *id = vfiodev_dma_alloc(d, 4096, 4096, 0, &idb);
    uint8_t *data = vfiodev_dma_alloc(d, 4096, 4096, 0, &datab);
    uint32_t c[16] = { 0x06 | 1 << 16 };
    memcpy(&c[6], &idb, 8);
    c[10] = 1;
    CHECK(submit(&a, c, dstrd) == 0 && !memcmp(id + 24, "QEMU", 4), "identify");
    memset(c, 0, sizeof c);
    c[0] = 0x05 | 2 << 16;
    memcpy(&c[6], &io.cq_bus, 8);
    c[10] = 15 << 16 | 1;
    c[11] = 2 | 1;                      /* (vector 0, the one we have) */
    CHECK(submit(&a, c, dstrd) == 0, "I/O completion queue");
    memset(c, 0, sizeof c);
    c[0] = 0x01 | 3 << 16;
    memcpy(&c[6], &io.sq_bus, 8);
    c[10] = 15 << 16 | 1;
    c[11] = 1 << 16 | 1;
    CHECK(submit(&a, c, dstrd) == 0, "I/O submission queue");
    memset(c, 0, sizeof c);
    c[0] = 0x02 | 4 << 16;
    c[1] = 1;
    memcpy(&c[6], &datab, 8);
    CHECK(submit(&io, c, dstrd) == 0 && !memcmp(data, "RAINYDAY-VFIO-TEST", 18), "read block 0");
    int mmu = vfiodev_iommu(d);
    char name[16];
    snprintf(name, sizeof name, "%s", vfiodev_name(d));
    vfiodev_close(d);
    if (!fails)
        printf("vfiodev_test: ok (%s, %s)\n", name, mmu ? "IOMMU" : "no IOMMU");
    return fails != 0;
}
