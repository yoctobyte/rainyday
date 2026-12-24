/* vfiodev: see vfiodev.h. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64            /* (a region's offset: its index << 40) */
#include "vfiodev.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <rainyday/vfio_platform.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHUNK  (2u << 20)               /* DMA memory comes in 2 MiB pieces */
#define NCHUNK 128                      /* (256 MiB: a GPU driver's GTT) */
#define UNIT   64                       /* allocated in 64-byte units */
#define UNITS  (CHUNK / UNIT)
#define IOVA0  0x10000000ULL            /* (with an IOMMU: where the pieces go) */
#define MAXIRQ 32

struct chunk {
    uint8_t *va;
    uint64_t bus;
    uint8_t used[UNITS / 8];
};

struct vfiodev {
    int container, group, dev, type1;
    int plat;                           /* a chip's device (rainyday/vfio_platform.h), and its DMA memory's address */
    uint64_t plat_bus;
    char compatible[64];
    char name[16];
    uint64_t cfg_off;
    struct {
        uint64_t off, size, pa;
        volatile void *map;
        int io;
    } bar[6];
    int irq_index, irq_count;
    int irq_fd[MAXIRQ];
    struct chunk *chunk[NCHUNK];
    int nchunk;
    pthread_mutex_t lock;
};

static int first_group(char *out, size_t n)
{
    DIR *d = opendir("/dev/vfio");
    struct dirent *e;
    int r = -1;
    if (!d)
        return -1;
    while (r < 0 && (e = readdir(d)))
        if (!strncmp(e->d_name, "noiommu-", 8) || !strncmp(e->d_name, "platform-", 9) || (e->d_name[0] >= '0' && e->d_name[0] <= '9')) {
            snprintf(out, n, "/dev/vfio/%.200s", e->d_name);
            r = 0;
        }
    closedir(d);
    return r;
}

static struct vfiodev *fail(struct vfiodev *d, const char **why, const char *what)
{
    int e = errno;
    if (why)
        *why = what;
    vfiodev_close(d);
    errno = e;
    return 0;
}

/* the interrupts it will use: MSI-X (msix), else MSI, else the INTx pin */
static void pick_irq(struct vfiodev *d, int msix)
{
    struct vfio_irq_info ii = { .argsz = sizeof ii, .index = VFIO_PCI_MSIX_IRQ_INDEX };
    d->irq_index = -1;
    d->irq_count = 0;
    if (msix && ioctl(d->dev, VFIO_DEVICE_GET_IRQ_INFO, &ii) == 0 && ii.count) {
        d->irq_index = VFIO_PCI_MSIX_IRQ_INDEX;
        d->irq_count = (int)ii.count;
    } else {
        ii.index = VFIO_PCI_MSI_IRQ_INDEX;
        if (ioctl(d->dev, VFIO_DEVICE_GET_IRQ_INFO, &ii) == 0 && ii.count) {
            d->irq_index = VFIO_PCI_MSI_IRQ_INDEX;
            d->irq_count = 1;
        } else {
            ii.index = VFIO_PCI_INTX_IRQ_INDEX;     /* the pin: masked as it fires, until vfiodev_irq_done */
            if (ioctl(d->dev, VFIO_DEVICE_GET_IRQ_INFO, &ii) == 0 && ii.count && (d->plat || vfiodev_cfg_read32(d, 0x3C) >> 8 & 0xFF)) {
                d->irq_index = VFIO_PCI_INTX_IRQ_INDEX;
                d->irq_count = 1;
            }
        }
    }
    if (d->irq_count > MAXIRQ)
        d->irq_count = MAXIRQ;
}

static void pagemap_open(void);         /* (DMA memory, below) */

/* a chip's device: its node is the device itself */
static struct vfiodev *open_platform(struct vfiodev *d, const char *path, const char **why)
{
    struct rainyday_vfio_platform p;
    struct vfio_region_info r = { .argsz = sizeof r, .index = RAINYDAY_VFIO_PLATFORM_REGS };
    d->plat = 1;
    if ((d->dev = open(path, O_RDWR | O_CLOEXEC)) < 0)
        return fail(d, why, "open the device");
    if (ioctl(d->dev, RAINYDAY_VFIO_PLATFORM_INFO, &p) < 0 || p.dma_size < CHUNK || p.dma_bus & (CHUNK - 1))
        return fail(d, why, "RAINYDAY_VFIO_PLATFORM_INFO");
    if (ioctl(d->dev, VFIO_DEVICE_GET_REGION_INFO, &r) < 0)
        return fail(d, why, "its registers");
    snprintf(d->name, sizeof d->name, "%s", strrchr(path, '/') + 1);
    snprintf(d->compatible, sizeof d->compatible, "%s", p.compatible);
    d->plat_bus = p.dma_bus;
    d->bar[0].off = r.offset;
    d->bar[0].size = r.size;
    pick_irq(d, 0);
    return d;
}

struct vfiodev *vfiodev_open(const char *group, const char *name, const char **why)
{
    char path[256];
    struct vfiodev *d = calloc(1, sizeof *d);
    if (!d)
        return 0;
    d->container = d->group = d->dev = -1;
    d->irq_index = -1;
    for (int i = 0; i < MAXIRQ; i++)
        d->irq_fd[i] = -1;
    pthread_mutex_init(&d->lock, 0);
    if (!group) {
        if (first_group(path, sizeof path) < 0) {
            errno = ENODEV;
            return fail(d, why, "no VFIO group in /dev/vfio");
        }
        group = path;
    }
    if (strstr(group, "/platform-"))
        return open_platform(d, group, why);
    d->type1 = strstr(group, "noiommu-") == 0;
    if (!d->type1)
        pagemap_open();                 /* (now, as the opener: see phys_of) */
    if ((d->container = open("/dev/vfio/vfio", O_RDWR | O_CLOEXEC)) < 0)
        return fail(d, why, "open /dev/vfio/vfio");
    if ((d->group = open(group, O_RDWR | O_CLOEXEC)) < 0)
        return fail(d, why, "open the group");
    if (ioctl(d->group, VFIO_GROUP_SET_CONTAINER, &d->container) < 0)
        return fail(d, why, "VFIO_GROUP_SET_CONTAINER");
    if (ioctl(d->container, VFIO_SET_IOMMU, d->type1 ? VFIO_TYPE1v2_IOMMU : VFIO_NOIOMMU_IOMMU) < 0 &&
        (!d->type1 || ioctl(d->container, VFIO_SET_IOMMU, VFIO_TYPE1_IOMMU) < 0))
        return fail(d, why, "VFIO_SET_IOMMU");
    if (name) {
        snprintf(d->name, sizeof d->name, "%s", name);
        d->dev = ioctl(d->group, VFIO_GROUP_GET_DEVICE_FD, d->name);
    } else {                            /* (whichever it holds) */
        for (int bus = 0; bus < 8 && d->dev < 0; bus++)
            for (int df = 0; df < 256 && d->dev < 0; df++) {
                snprintf(d->name, sizeof d->name, "0000:%02x:%02x.%d", bus, df >> 3, df & 7);
                d->dev = ioctl(d->group, VFIO_GROUP_GET_DEVICE_FD, d->name);
            }
    }
    if (d->dev < 0)
        return fail(d, why, "VFIO_GROUP_GET_DEVICE_FD");
    struct vfio_region_info r = { .argsz = sizeof r, .index = VFIO_PCI_CONFIG_REGION_INDEX };
    if (ioctl(d->dev, VFIO_DEVICE_GET_REGION_INFO, &r) < 0)
        return fail(d, why, "the configuration region");
    d->cfg_off = r.offset;
    for (int i = 0; i < 6; i++) {
        struct vfio_region_info b = { .argsz = sizeof b, .index = (uint32_t)i };
        if (ioctl(d->dev, VFIO_DEVICE_GET_REGION_INFO, &b) < 0 || !b.size)
            continue;
        uint32_t lo = vfiodev_cfg_read32(d, 0x10 + 4 * i);
        d->bar[i].off = b.offset;
        d->bar[i].size = b.size;
        d->bar[i].io = lo & 1;
        d->bar[i].pa = d->bar[i].io ? (lo & ~3u) : (lo & ~0xFu);
        if (!d->bar[i].io && (lo & 6) == 4 && i < 5)
            d->bar[i].pa |= (uint64_t)vfiodev_cfg_read32(d, 0x14 + 4 * i) << 32;
    }
    pick_irq(d, 1);
    /* its registers decoded (memory, and I/O ports if it has them); bus
       mastering stays off until the driver has quieted the device
       (vfiodev_bus_master): one left running by a driver that died still
       holds that driver's DMA addresses, memory that is someone else's now */
    int io = 0;
    for (int i = 0; i < 6; i++)
        io |= d->bar[i].size && d->bar[i].io;
    uint32_t cmd = vfiodev_cfg_read32(d, 4);
    vfiodev_cfg_write32(d, 4, ((cmd & 0xFFFF) & ~4u) | 2 | (io ? 1u : 0u));
    return d;
}

void vfiodev_bus_master(struct vfiodev *d, int on)
{
    if (d->plat)
        return;
    uint32_t cmd = vfiodev_cfg_read32(d, 4) & 0xFFFF;
    vfiodev_cfg_write32(d, 4, on ? cmd | 4 : cmd & ~4u);
}

void vfiodev_close(struct vfiodev *d)
{
    if (!d)
        return;
    for (int i = 0; i < MAXIRQ; i++)
        if (d->irq_fd[i] >= 0)
            close(d->irq_fd[i]);
    for (int i = 0; i < 6; i++)
        if (d->bar[i].map)
            munmap((void *)d->bar[i].map, d->bar[i].size);
    if (d->dev >= 0)
        close(d->dev);
    for (int i = 0; i < d->nchunk; i++) {
        munmap(d->chunk[i]->va, CHUNK);
        free(d->chunk[i]);
    }
    if (d->group >= 0)
        close(d->group);
    if (d->container >= 0)
        close(d->container);
    free(d);
}

const char *vfiodev_name(struct vfiodev *d) { return d->name; }
const char *vfiodev_compatible(struct vfiodev *d) { return d->compatible; }
int vfiodev_iommu(struct vfiodev *d) { return d->type1; }

uint32_t vfiodev_cfg_read32(struct vfiodev *d, int reg)
{
    uint32_t v = 0xFFFFFFFFu;
    if (d->plat || pread(d->dev, &v, 4, (off_t)(d->cfg_off + (uint64_t)reg)) != 4)
        return 0xFFFFFFFFu;
    return v;
}

void vfiodev_cfg_write32(struct vfiodev *d, int reg, uint32_t v)
{
    if (d->plat || pwrite(d->dev, &v, 4, (off_t)(d->cfg_off + (uint64_t)reg)) != 4)
        return;
}

uint32_t vfiodev_cfg_read(struct vfiodev *d, int reg, int width)
{
    uint32_t v = 0;
    if (d->plat || (width != 1 && width != 2 && width != 4) ||
        pread(d->dev, &v, (size_t)width, (off_t)(d->cfg_off + (uint64_t)reg)) != width)
        return width == 1 ? 0xFFu : width == 2 ? 0xFFFFu : 0xFFFFFFFFu;
    return v;
}

void vfiodev_cfg_write(struct vfiodev *d, int reg, uint32_t v, int width)
{
    if (!d->plat && (width == 1 || width == 2 || width == 4))
        if (pwrite(d->dev, &v, (size_t)width, (off_t)(d->cfg_off + (uint64_t)reg)) != width)
            return;
}

int vfiodev_bar_info(struct vfiodev *d, int n, uint64_t *pa, uint64_t *size, int *fd, uint64_t *off, int *io)
{
    if (n < 0 || n > 5 || !d->bar[n].size)
        return -1;
    *pa = d->bar[n].pa;
    *size = d->bar[n].size;
    *fd = d->dev;
    *off = d->bar[n].off;
    *io = d->bar[n].io;
    return 0;
}

volatile void *vfiodev_bar(struct vfiodev *d, int n, uint64_t *size)
{
    if (n < 0 || n > 5 || !d->bar[n].size || d->bar[n].io)
        return 0;
    pthread_mutex_lock(&d->lock);
    if (!d->bar[n].map) {
        void *m = mmap(0, d->bar[n].size, PROT_READ | PROT_WRITE, MAP_SHARED, d->dev, (off_t)d->bar[n].off);
        d->bar[n].map = m == MAP_FAILED ? 0 : m;
    }
    pthread_mutex_unlock(&d->lock);
    if (size)
        *size = d->bar[n].size;
    return d->bar[n].map;
}

int vfiodev_io_bar(struct vfiodev *d, int n, uint64_t *size)
{
    if (n < 0 || n > 5 || !d->bar[n].size || !d->bar[n].io)
        return -1;
    if (size)
        *size = d->bar[n].size;
    return 0;
}

uint32_t vfiodev_io_read(struct vfiodev *d, int n, int off, int width)
{
    uint32_t v = 0;
    if (pread(d->dev, &v, (size_t)width, (off_t)(d->bar[n].off + (uint64_t)off)) != width)
        return ~0u;
    return width == 1 ? v & 0xFF : width == 2 ? v & 0xFFFF : v;
}

void vfiodev_io_write(struct vfiodev *d, int n, int off, int width, uint32_t v)
{
    if (pwrite(d->dev, &v, (size_t)width, (off_t)(d->bar[n].off + (uint64_t)off)) != width)
        return;
}

int vfiodev_bar_of(struct vfiodev *d, uint64_t pa, uint64_t *offset)
{
    for (int i = 0; i < 6; i++)
        if (d->bar[i].size && !d->bar[i].io && pa >= d->bar[i].pa && pa < d->bar[i].pa + d->bar[i].size) {
            if (offset)
                *offset = pa - d->bar[i].pa;
            return i;
        }
    return -1;
}

int vfiodev_irq_count(struct vfiodev *d) { return d->irq_count; }

int vfiodev_irq_single(struct vfiodev *d)
{
    pthread_mutex_lock(&d->lock);
    for (int i = 0; i < d->irq_count; i++)
        if (d->irq_fd[i] >= 0) {
            pthread_mutex_unlock(&d->lock);
            return -1;                  /* (too late: one is in use) */
        }
    pick_irq(d, 0);
    pthread_mutex_unlock(&d->lock);
    return d->irq_count ? 0 : -1;
}

int vfiodev_irq(struct vfiodev *d, int i)
{
    if (i < 0 || i >= d->irq_count)
        return -1;
    pthread_mutex_lock(&d->lock);
    if (d->irq_fd[i] < 0) {
        int fd = eventfd(0, EFD_CLOEXEC);
        char buf[sizeof(struct vfio_irq_set) + 4];
        struct vfio_irq_set *s = (struct vfio_irq_set *)buf;
        s->argsz = sizeof buf;
        s->flags = VFIO_IRQ_SET_DATA_EVENTFD | VFIO_IRQ_SET_ACTION_TRIGGER;
        s->index = (uint32_t)d->irq_index;
        s->start = (uint32_t)i;
        s->count = 1;
        memcpy(s->data, &fd, 4);
        if (fd >= 0 && ioctl(d->dev, VFIO_DEVICE_SET_IRQS, s) == 0)
            d->irq_fd[i] = fd;
        else if (fd >= 0)
            close(fd);
    }
    int r = d->irq_fd[i];
    pthread_mutex_unlock(&d->lock);
    return r;
}

void vfiodev_irq_done(struct vfiodev *d, int i)
{
    if (d->irq_index != VFIO_PCI_INTX_IRQ_INDEX || i != 0)
        return;
    struct vfio_irq_set s = { .argsz = sizeof s, .flags = VFIO_IRQ_SET_DATA_NONE | VFIO_IRQ_SET_ACTION_UNMASK,
                              .index = VFIO_PCI_INTX_IRQ_INDEX, .start = 0, .count = 1 };
    ioctl(d->dev, VFIO_DEVICE_SET_IRQS, &s);
}

/* ---- DMA memory ---- */

/* without an IOMMU, the bus addresses are the frames' (pagemap). It is
   opened once, with the device, while the driver is still root: frame
   numbers are shown by the opener's right (Linux's and Rainyday's
   pagemap), and a driver that gives up root later (drmhost as drv-gpu)
   cannot open it then (its /proc entries are root's once it is not
   dumpable) yet still needs its new buffers' addresses */
static int pagemap_fd = -1;

static void pagemap_open(void)
{
    if (pagemap_fd < 0)
        pagemap_fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
}

static uint64_t phys_of(void *va)
{
    uint64_t e = 0;
    pagemap_open();
    if (pagemap_fd < 0)
        return 0;
    if (pread(pagemap_fd, &e, 8, (off_t)((uintptr_t)va / 4096 * 8)) != 8)
        e = 0;
    if (!(e >> 63) || !(e & ((1ULL << 55) - 1)))
        return 0;                       /* (not there, or no right to see frames) */
    return (e & ((1ULL << 55) - 1)) * 4096;
}

static struct chunk *new_chunk(struct vfiodev *d)
{
    if (d->nchunk == (d->plat ? 1 : NCHUNK))
        return 0;
    struct chunk *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    void *va;
    if (d->plat) {                      /* the kernel's piece, all there is */
        va = mmap(0, CHUNK, PROT_READ | PROT_WRITE, MAP_SHARED, d->dev, (off_t)RAINYDAY_VFIO_PLATFORM_DMA << 40);
        if (va == MAP_FAILED) {
            free(c);
            return 0;
        }
    } else if (d->type1) {
        /* aligned in our address space as at the IOMMU (CHUNK), so an
           allocation's alignment holds for its address and its bus address
           alike: twice the size mapped, the ends given back */
        uint8_t *m = mmap(0, 2 * CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) {
            free(c);
            return 0;
        }
        uint8_t *a = (uint8_t *)(((uintptr_t)m + CHUNK - 1) & ~(uintptr_t)(CHUNK - 1));
        if (a > m)
            munmap(m, (size_t)(a - m));
        if (a + CHUNK < m + 2 * CHUNK)
            munmap(a + CHUNK, (size_t)(m + 2 * CHUNK - (a + CHUNK)));
        va = a;
    } else {                            /* a huge page: aligned by itself */
        va = mmap(0, CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (va == MAP_FAILED) {
            free(c);
            return 0;
        }
    }
    c->va = va;
    if (d->plat) {
        c->bus = d->plat_bus;
    } else if (d->type1) {
        c->bus = IOVA0 + (uint64_t)d->nchunk * CHUNK;
        struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m,
            .flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE,
            .vaddr = (uintptr_t)va, .iova = c->bus, .size = CHUNK };
        if (ioctl(d->container, VFIO_IOMMU_MAP_DMA, &m) < 0)
            c->bus = 0;
    } else {
        c->bus = phys_of(va);           /* (a huge page: contiguous, 2 MiB aligned) */
    }
    if (!c->bus || (c->bus & (CHUNK - 1))) {
        munmap(va, CHUNK);
        free(c);
        return 0;
    }
    d->chunk[d->nchunk++] = c;
    return c;
}

static int used(struct chunk *c, size_t u) { return c->used[u / 8] >> (u % 8) & 1; }

static void mark(struct chunk *c, size_t from, size_t n, int on)
{
    for (size_t u = from; u < from + n; u++)
        if (on)
            c->used[u / 8] |= (uint8_t)(1 << (u % 8));
        else
            c->used[u / 8] &= (uint8_t)~(1 << (u % 8));
}

/* the first fit in c: units, aligned, within the boundary; -1: none */
static long fit(struct chunk *c, size_t n, size_t align, size_t boundary)
{
    size_t step = align > UNIT ? align / UNIT : 1, units = (n + UNIT - 1) / UNIT;
    for (size_t at = 0; at + units <= UNITS; at += step) {
        uint64_t lo = c->bus + at * UNIT, hi = lo + n - 1;
        if (boundary && lo / boundary != hi / boundary)
            continue;
        size_t k = 0;
        while (k < units && !used(c, at + k))
            k++;
        if (k == units)
            return (long)at;
    }
    return -1;
}

void *vfiodev_dma_alloc(struct vfiodev *d, size_t n, size_t align, size_t boundary, uint64_t *bus)
{
    if (!n || n > CHUNK || align > CHUNK || (align & (align - 1)) || (boundary & (boundary - 1)) ||
        (boundary && n > boundary))
        return 0;
    void *va = 0;
    pthread_mutex_lock(&d->lock);
    for (int i = 0; i <= d->nchunk && !va; i++) {
        struct chunk *c = i < d->nchunk ? d->chunk[i] : new_chunk(d);
        if (!c)
            break;
        long at = fit(c, n, align, boundary);
        if (at < 0)
            continue;
        mark(c, (size_t)at, (n + UNIT - 1) / UNIT, 1);
        va = c->va + (size_t)at * UNIT;
        memset(va, 0, n);
        if (bus)
            *bus = c->bus + (uint64_t)at * UNIT;
    }
    pthread_mutex_unlock(&d->lock);
    return va;
}

static struct chunk *chunk_of(struct vfiodev *d, const void *va)
{
    for (int i = 0; i < d->nchunk; i++)
        if ((const uint8_t *)va >= d->chunk[i]->va && (const uint8_t *)va < d->chunk[i]->va + CHUNK)
            return d->chunk[i];
    return 0;
}

void vfiodev_dma_free(struct vfiodev *d, void *va, size_t n)
{
    pthread_mutex_lock(&d->lock);
    struct chunk *c = chunk_of(d, va);
    if (c)
        mark(c, (size_t)((uint8_t *)va - c->va) / UNIT, (n + UNIT - 1) / UNIT, 0);
    pthread_mutex_unlock(&d->lock);
}

uint64_t vfiodev_dma_bus(struct vfiodev *d, const void *va)
{
    pthread_mutex_lock(&d->lock);
    struct chunk *c = chunk_of(d, va);
    uint64_t b = c ? c->bus + (uint64_t)((const uint8_t *)va - c->va) : 0;
    pthread_mutex_unlock(&d->lock);
    return b;
}

int vfiodev_dma_reserve(struct vfiodev *d, size_t n)
{
    int r = 0;
    if (d->plat && n > CHUNK)
        n = CHUNK;                      /* (never more: what does not fit fails when asked for) */
    pthread_mutex_lock(&d->lock);
    while (r == 0 && (size_t)d->nchunk * CHUNK < n)
        if (!new_chunk(d))
            r = -1;
    pthread_mutex_unlock(&d->lock);
    return r;
}

int vfiodev_device_fd(struct vfiodev *d) { return d->dev; }

/* ---- user memory for the device (a memfd's shared mapping: memory a
   client maps too) ---- */

#define IOVA_USER 0x40000000ULL         /* (with an IOMMU: above the pieces; 39-bit space) */
#define IOVA_END  (1ULL << 39)
#define NFREE 64

static uint64_t user_next = IOVA_USER;
static struct { uint64_t bus, len; } user_free[NFREE];   /* ranges given back, for reuse */

static uint64_t user_iova(size_t len)   /* (the lock held) */
{
    for (int i = 0; i < NFREE; i++)
        if (user_free[i].len >= len) {
            uint64_t b = user_free[i].bus;
            user_free[i].bus += len;
            user_free[i].len -= len;
            return b;
        }
    if (user_next + len > IOVA_END)
        return 0;
    uint64_t b = user_next;
    user_next += len;
    return b;
}

static void user_iova_put(uint64_t bus, size_t len)
{
    for (int i = 0; i < NFREE; i++)
        if (!user_free[i].len) {
            user_free[i].bus = bus;
            user_free[i].len = len;
            return;
        }
    /* (no room to remember it: that range stays unused) */
}

int vfiodev_dma_map_user(struct vfiodev *d, void *va, size_t n, uint64_t *bus)
{
    size_t pages = (n + 4095) / 4096;
    if (!n || ((uintptr_t)va & 4095) || d->plat)       /* (a chip's device: caches would hide it) */
        return -1;
    for (size_t i = 0; i < pages; i++)  /* (each page there before its address is asked for) */
        (void)*(volatile uint8_t *)((uint8_t *)va + i * 4096);
    if (d->type1) {
        pthread_mutex_lock(&d->lock);
        uint64_t b = user_iova(pages * 4096);
        if (b) {
            struct vfio_iommu_type1_dma_map m = { .argsz = sizeof m,
                .flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE,
                .vaddr = (uintptr_t)va, .iova = b, .size = pages * 4096 };
            if (ioctl(d->container, VFIO_IOMMU_MAP_DMA, &m) < 0) {
                user_iova_put(b, pages * 4096);
                b = 0;
            }
        }
        pthread_mutex_unlock(&d->lock);
        if (!b)
            return -1;
        for (size_t i = 0; i < pages; i++)
            bus[i] = b + i * 4096;
        return 0;
    }
    for (size_t i = 0; i < pages; i++)
        if (!(bus[i] = phys_of((uint8_t *)va + i * 4096)))
            return -1;
    return 0;
}

void vfiodev_dma_unmap_user(struct vfiodev *d, void *va, size_t n, uint64_t bus0)
{
    size_t len = (n + 4095) / 4096 * 4096;
    (void)va;
    if (!d->type1 || !bus0)
        return;
    struct vfio_iommu_type1_dma_unmap u = { .argsz = sizeof u, .iova = bus0, .size = len };
    pthread_mutex_lock(&d->lock);
    if (ioctl(d->container, VFIO_IOMMU_UNMAP_DMA, &u) == 0)
        user_iova_put(bus0, len);
    pthread_mutex_unlock(&d->lock);
}
