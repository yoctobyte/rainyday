/* Rainyday: the virtio transports (dev/virtio.h), from the virtio
   specification (OASIS, version 1.2: 4.1, "Virtio Over PCI Bus", with its
   legacy interface sections for the old one; 4.2, "Virtio Over MMIO"). */
#include <stdint.h>
#include "virtio.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "asm/irq.h"
#include "../mm.h"
#include "dma.h"
#include "asm/io.h"

/* legacy registers (I/O space; the device's configuration follows at 0x14
   while MSI-X is off, which it stays here) */
#define L_HOST_FEATURES  0x00
#define L_GUEST_FEATURES 0x04
#define L_QUEUE_PFN      0x08
#define L_QUEUE_SIZE     0x0C
#define L_QUEUE_SELECT   0x0E
#define L_QUEUE_NOTIFY   0x10
#define L_STATUS         0x12
#define L_ISR            0x13
#define L_CONFIG         0x14

/* the modern common configuration structure */
#define C_DFSELECT     0x00
#define C_DF           0x04
#define C_GFSELECT     0x08
#define C_GF           0x0C
#define C_MSIX_CONFIG  0x10
#define C_STATUS       0x14
#define C_Q_SELECT     0x16
#define C_Q_SIZE       0x18
#define C_Q_MSIX       0x1A
#define C_Q_ENABLE     0x1C
#define C_Q_NOTIFY_OFF 0x1E
#define C_Q_DESC       0x20
#define C_Q_DRIVER     0x28
#define C_Q_DEVICE     0x30

#define S_ACK         1
#define S_DRIVER      2
#define S_DRIVER_OK   4
#define S_FEATURES_OK 8

#define NO_VECTOR 0xFFFF

/* virtio-mmio registers (version 2) */
#define M_MAGIC        0x000            /* "virt" */
#define M_VERSION      0x004
#define M_DEVICE_ID    0x008
#define M_DF           0x010
#define M_DFSELECT     0x014
#define M_GF           0x020
#define M_GFSELECT     0x024
#define M_Q_SELECT     0x030
#define M_Q_NUM_MAX    0x034
#define M_Q_NUM        0x038
#define M_Q_READY      0x044
#define M_Q_NOTIFY     0x050
#define M_INT_STATUS   0x060
#define M_INT_ACK      0x064
#define M_STATUS       0x070
#define M_Q_DESC       0x080
#define M_Q_DRIVER     0x090
#define M_Q_DEVICE     0x0A0
#define M_CONFIG       0x100

static uint32_t m32(struct vio *v, int o) { return readl(v->mmio + o); }
static void mw32(struct vio *v, int o, uint32_t x) { writel(x, v->mmio + o); }
static void mw64(struct vio *v, int o, uint64_t x)
{
    mw32(v, o, (uint32_t)x);
    mw32(v, o + 4, (uint32_t)(x >> 32));
}

#define NMMIO 40                        /* (QEMU's aarch64 virt has 32 slots, most empty) */
static struct {
    uint64_t base, size;
    uint32_t gsi;
    volatile uint8_t *regs;             /* mapped on the first look (0: not yet) */
    int quiet;                          /* a slot the firmware told of: empty is no news */
    int usable;                         /* a version 2 device was there */
    void (*suspend)(void *), (*resume)(void *);         /* (vio_set_pm) */
    void *arg;
} mmio_devs[NMMIO];
static int nmmio;

static uint64_t number(const char **p)
{
    const char *s = *p;
    uint64_t v = 0;
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        base = 16, s += 2;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 :
                *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : 99;
        if (d >= base)
            break;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    *p = s;
    return v;
}

void virtio_mmio_add(uint64_t base, uint64_t size, uint32_t gsi)
{
    if (nmmio == NMMIO) {
        kprintf("rainyday: virtio-mmio at %#llx: one too many (%d)\n", base, NMMIO);
        return;
    }
    mmio_devs[nmmio].base = base;
    mmio_devs[nmmio].size = size;
    mmio_devs[nmmio].gsi = gsi;
    mmio_devs[nmmio].quiet = 1;
    nmmio++;
}

int virtio_mmio_param(const char *s)
{
    uint64_t size = number(&s);
    if (*s == 'K' || *s == 'k')
        size <<= 10, s++;
    else if (*s == 'M' || *s == 'm')
        size <<= 20, s++;
    if (*s++ != '@')
        return -1;
    uint64_t base = number(&s);
    if (*s++ != ':' || nmmio == NMMIO)
        return -1;
    uint64_t gsi = number(&s);
    virtio_mmio_add(base, size, (uint32_t)gsi);
    mmio_devs[nmmio - 1].quiet = 0;
    return 0;
}

void vio_where(struct vio *v, char *buf, int n)
{
    if (v->mmio)
        ksnprintf(buf, (size_t)n, "mmio %#llx", v->mmio_base);
    else
        ksnprintf(buf, (size_t)n, "%d:%d.%d", v->pci.bus, v->pci.dev, v->pci.fn);
}

static uint8_t  c8(struct vio *v, int o)  { return readb(v->common + o); }
static uint16_t c16(struct vio *v, int o) { return readw(v->common + o); }
static uint32_t c32(struct vio *v, int o) { return readl(v->common + o); }
static void w8(struct vio *v, int o, uint8_t x)   { writeb(x, v->common + o); }
static void w16(struct vio *v, int o, uint16_t x) { writew(x, v->common + o); }
static void w32(struct vio *v, int o, uint32_t x) { writel(x, v->common + o); }
static void w64(struct vio *v, int o, uint64_t x)
{
    w32(v, o, (uint32_t)x);
    w32(v, o + 4, (uint32_t)(x >> 32));
}

static uint8_t status(struct vio *v)
{
    if (v->mmio)
        return (uint8_t)m32(v, M_STATUS);
    return v->io ? inb(v->io + L_STATUS) : c8(v, C_STATUS);
}

static void set_status(struct vio *v, uint8_t s)
{
    if (v->mmio)
        mw32(v, M_STATUS, s);
    else if (v->io)
        outb(v->io + L_STATUS, s);
    else
        w8(v, C_STATUS, s);
}

int vio_find(int type, int nth, struct pci_dev *out)
{
    /* transitional: net 0x1000, block 0x1001; modern: 0x1040 + type */
    uint16_t legacy = type == 1 ? 0x1000 : type == 2 ? 0x1001 : 0;
    int i = 0;
    if (legacy)
        for (; pci_find_nth(VIRTIO_VENDOR, legacy, i, out) == 0; i++)
            if (i == nth)
                return 0;
    return pci_find_nth(VIRTIO_VENDOR, (uint16_t)(0x1040 + type), nth - i, out);
}

/* a structure a vendor capability points at */
static volatile uint8_t *structure(const struct pci_dev *d, int cap, uint32_t minlen)
{
    uint32_t bar = pci_read32(d, (uint8_t)(cap + 4)) & 0xFF;
    uint32_t off = pci_read32(d, (uint8_t)(cap + 8));
    uint32_t len = pci_read32(d, (uint8_t)(cap + 12));
    if (bar > 5 || len < minlen)
        return 0;
    uint64_t base = pci_bar_addr(d, (int)bar);
    if (!base)
        return 0;
    return ioremap(base + off, len);
}

static int modern(struct vio *v, const struct pci_dev *d)
{
    if (!(pci_read32(d, 0x04) >> 16 & 0x10))
        return -1;
    int cap = pci_read32(d, 0x34) & 0xFC;
    for (int n = 0; cap && n < 48; n++) {
        uint32_t w0 = pci_read32(d, (uint8_t)cap);
        if ((w0 & 0xFF) == 0x09) {                     /* vendor specific: virtio's */
            int type = (int)(w0 >> 24);
            if (type == 1 && !v->common)
                v->common = structure(d, cap, 0x38);
            else if (type == 2 && !v->notify) {
                v->notify = structure(d, cap, 2);
                v->notify_mult = pci_read32(d, (uint8_t)(cap + 16));
            } else if (type == 3 && !v->isr)
                v->isr = structure(d, cap, 1);
            else if (type == 4 && !v->dev)
                v->dev = structure(d, cap, 1);
        }
        cap = (w0 >> 8) & 0xFC;
    }
    return v->common && v->notify && v->isr ? 0 : -1;
}

/* A transitional device by its I/O ports first, where they are the CPU's own.
   Elsewhere they are a bridge's window in memory, of which the firmware may
   be wrong (QEMU's ACPI tables for LoongArch are, by 0x4000): by its modern
   structures, if it has them */
#ifdef ARCH_HAS_PORTS
#define PORTS_FIRST 1
#else
#define PORTS_FIRST 0
#endif

int vio_open(struct vio *v, const struct pci_dev *d)
{
    memset(v, 0, sizeof *v);
    v->pci = *d;
    uint32_t bar0 = pci_bar(d, 0);
    /* (an I/O BAR given no address: behind a bridge without an I/O window) */
    int ports = !CPU_BIG_ENDIAN && d->device < 0x1040 && (bar0 & 1) && (bar0 & ~3u), found = 0;
    if (!ports || !PORTS_FIRST) {
        pci_enable_mem_and_dma(d);
        found = modern(v, d) == 0;
        if (!found && !ports) {
            kprintf("virtio: %d:%d.%d: no structures to drive it by\n", d->bus, d->dev, d->fn);
            return -1;
        }
    }
    if (!found) {
        v->io = (uint16_t)(bar0 & ~3u);
        pci_enable_io_and_dma(d);
    }
    set_status(v, 0);                                  /* reset */
    if (!v->io)
        for (int i = 0; i < 100000 && c8(v, C_STATUS); i++)
            cpu_relax();
    set_status(v, S_ACK);
    set_status(v, S_ACK | S_DRIVER);
    return 0;
}

/* suspend to RAM: the device reset, so it does nothing more (no DMA) */
void vio_stop(struct vio *v)
{
    set_status(v, 0);
}

/* after the wake: as vio_open left it (reset, a driver here), the
   structures already found; the driver negotiates and sets up its queues
   again. Its MSI-X table came back with its configuration space. */
void vio_restart(struct vio *v)
{
    if (!v->mmio) {
        if (v->io)
            pci_enable_io_and_dma(&v->pci);
        else
            pci_enable_mem_and_dma(&v->pci);
    }
    set_status(v, 0);
    if (!v->io)
        for (int i = 0; i < 100000 && status(v); i++)
            cpu_relax();
    set_status(v, S_ACK);
    set_status(v, S_ACK | S_DRIVER);
    if (v->msix)
        w16(v, C_MSIX_CONFIG, NO_VECTOR);
}

int vio_open_mmio(struct vio *v, int type, int nth)
{
    for (int i = 0; i < nmmio; i++) {
        if (!mmio_devs[i].regs) {       /* the first look: map it, and say what is wrong with it */
            volatile uint8_t *r = ioremap(mmio_devs[i].base,
                                          mmio_devs[i].size < 0x200 ? 0x200 : mmio_devs[i].size);
            if (!r)
                continue;
            mmio_devs[i].regs = r;
            uint32_t magic = readl(r), ver = readl(r + M_VERSION);
            if (magic != 0x74726976 || !readl(r + M_DEVICE_ID)) {
                if (!mmio_devs[i].quiet)
                    kprintf("rainyday: virtio-mmio at %#llx: no device there\n", mmio_devs[i].base);
            } else if (ver != 2)
                kprintf("rainyday: virtio-mmio at %#llx: version %u (only 2, virtio 1.x, is driven;"
                        " QEMU: -global virtio-mmio.force-legacy=false)\n", mmio_devs[i].base, ver);
            else
                mmio_devs[i].usable = 1;
        }
        volatile uint8_t *r = mmio_devs[i].regs;
        if (!mmio_devs[i].usable || readl(r + M_DEVICE_ID) != (uint32_t)type)
            continue;
        if (nth-- > 0)
            continue;
        memset(v, 0, sizeof *v);
        v->mmio = r;
        v->mmio_base = mmio_devs[i].base;
        v->gsi = mmio_devs[i].gsi;
        set_status(v, 0);
        for (int k = 0; k < 100000 && m32(v, M_STATUS); k++)
            cpu_relax();
        set_status(v, S_ACK);
        set_status(v, S_ACK | S_DRIVER);
        return 0;
    }
    return -1;
}

/* what its driver does before a sleep and after: PCI's on PCI's list, the
   others here */
void vio_set_pm(struct vio *v, void (*suspend)(void *), void (*resume)(void *), void *arg)
{
    if (!v->mmio)
        pci_set_pm(&v->pci, suspend, resume, arg);
    for (int i = 0; v->mmio && i < nmmio; i++)
        if (mmio_devs[i].regs == v->mmio) {
            mmio_devs[i].suspend = suspend;
            mmio_devs[i].resume = resume;
            mmio_devs[i].arg = arg;
        }
}

void virtio_mmio_suspend(void *keep)
{
    for (int i = nmmio - 1; i >= 0; i--)
        if (mmio_devs[i].suspend && (!keep || mmio_devs[i].arg != keep))
            mmio_devs[i].suspend(mmio_devs[i].arg);
}

void virtio_mmio_resume(void)
{
    for (int i = 0; i < nmmio; i++)
        if (mmio_devs[i].resume)
            mmio_devs[i].resume(mmio_devs[i].arg);
}

int64_t vio_negotiate(struct vio *v, uint64_t want)
{
    if (v->mmio) {
        mw32(v, M_DFSELECT, 0);
        uint64_t f = m32(v, M_DF);
        mw32(v, M_DFSELECT, 1);
        f |= (uint64_t)m32(v, M_DF) << 32;
        if (!(f & VIO_F_VERSION_1))
            return -1;
        f &= want | VIO_F_VERSION_1;
        mw32(v, M_GFSELECT, 0);
        mw32(v, M_GF, (uint32_t)f);
        mw32(v, M_GFSELECT, 1);
        mw32(v, M_GF, (uint32_t)(f >> 32));
        set_status(v, S_ACK | S_DRIVER | S_FEATURES_OK);
        return status(v) & S_FEATURES_OK ? (int64_t)f : -1;
    }
    if (v->io) {
        uint32_t f = inl(v->io + L_HOST_FEATURES) & (uint32_t)want;
        outl(v->io + L_GUEST_FEATURES, f);
        return f;
    }
    w32(v, C_DFSELECT, 0);
    uint64_t f = c32(v, C_DF);
    w32(v, C_DFSELECT, 1);
    f |= (uint64_t)c32(v, C_DF) << 32;
    if (!(f & VIO_F_VERSION_1))
        return -1;
    f &= want | VIO_F_VERSION_1;
    w32(v, C_GFSELECT, 0);
    w32(v, C_GF, (uint32_t)f);
    w32(v, C_GFSELECT, 1);
    w32(v, C_GF, (uint32_t)(f >> 32));
    set_status(v, S_ACK | S_DRIVER | S_FEATURES_OK);
    if (!(status(v) & S_FEATURES_OK))
        return -1;
    return (int64_t)f;
}

int vio_queue(struct vio *v, int index, uint8_t *mem, uint16_t max, struct vq *q)
{
    uint16_t size;
    if (v->mmio) {
        mw32(v, M_Q_SELECT, (uint32_t)index);
        if (m32(v, M_Q_READY))
            return -1;
        size = (uint16_t)(m32(v, M_Q_NUM_MAX) < max ? m32(v, M_Q_NUM_MAX) : max);
    } else if (v->io) {
        outw(v->io + L_QUEUE_SELECT, (uint16_t)index);
        size = inw(v->io + L_QUEUE_SIZE);              /* (the legacy size is fixed) */
        if (size > VQ_MAXSIZE)
            return -1;
    } else {
        w16(v, C_Q_SELECT, (uint16_t)index);
        size = c16(v, C_Q_SIZE);
        if (size > max)
            size = max;
    }
    if (size == 0)
        return -1;
    memset(mem, 0, VQ_MEM);
    q->index = (uint16_t)index;
    q->size = size;
    q->last_used = 0;
    q->desc = (struct vq_desc *)mem;
    q->avail = (volatile uint16_t *)(mem + 16 * size);
    q->used = mem + ((16 * size + 6 + 2 * size + 4095) & ~4095UL);
    if (v->mmio) {
        mw32(v, M_Q_NUM, size);
        mw64(v, M_Q_DESC, dma_addr(q->desc));
        mw64(v, M_Q_DRIVER, dma_addr((const void *)q->avail));
        mw64(v, M_Q_DEVICE, dma_addr((const void *)q->used));
        mw32(v, M_Q_READY, 1);
        return 0;
    }
    if (v->io) {
        outl(v->io + L_QUEUE_PFN, (uint32_t)(dma_addr(mem) >> 12));
        return 0;
    }
    w16(v, C_Q_SIZE, size);
    w64(v, C_Q_DESC, dma_addr(q->desc));
    w64(v, C_Q_DRIVER, dma_addr((const void *)q->avail));
    w64(v, C_Q_DEVICE, dma_addr((const void *)q->used));
    q->notify_off = c16(v, C_Q_NOTIFY_OFF);
    w16(v, C_Q_MSIX, v->msix ? 0 : NO_VECTOR);
    if (v->msix && c16(v, C_Q_MSIX) != 0)
        return -1;
    w16(v, C_Q_ENABLE, 1);
    return 0;
}

void vio_irq(struct vio *v, void (*fn)(void))
{
    if (v->mmio) {
        irq_register_gsi(v->gsi, fn, 0);
        return;
    }
    if (!v->io && pci_msix_vec(&v->pci, fn, &v->msix_vec)) {
        v->msix = 1;
        w16(v, C_MSIX_CONFIG, NO_VECTOR);              /* (configuration changes: not wanted) */
        return;
    }
    if (v->pci.irq == 0 || v->pci.irq == 0xFF)
        pci_line_irq(&v->pci, fn);      /* (hot-added: no line register set; ACPI's routing) */
    else
        irq_register(v->pci.irq, fn);
}

void vio_irq_off(struct vio *v)
{
    if (v->msix)
        pci_msix_off(&v->pci, v->msix_vec);
    v->msix = 0;
}

void vio_ready(struct vio *v)
{
    set_status(v, (uint8_t)(S_ACK | S_DRIVER | S_DRIVER_OK | (v->io && !v->mmio ? 0 : S_FEATURES_OK)));
}

void vio_kick(struct vio *v, struct vq *q)
{
    dma_wmb();
    if (v->mmio)
        mw32(v, M_Q_NOTIFY, q->index);
    else if (v->io)
        outw(v->io + L_QUEUE_NOTIFY, q->index);
    else
        writew(q->index, v->notify + (uint32_t)q->notify_off * v->notify_mult);
}

uint8_t vio_isr(struct vio *v)
{
    if (v->mmio) {                      /* (acknowledged by writing it back) */
        uint32_t s = m32(v, M_INT_STATUS);
        mw32(v, M_INT_ACK, s);
        return (uint8_t)s;
    }
    return v->io ? inb(v->io + L_ISR) : readb(v->isr);
}

uint8_t vio_cfg8(struct vio *v, int off)
{
    if (v->mmio)
        return readb(v->mmio + M_CONFIG + off);
    if (v->io)
        return inb((uint16_t)(v->io + L_CONFIG + off));
    return v->dev ? readb(v->dev + off) : 0;
}

void vio_cfg8_set(struct vio *v, int off, uint8_t x)
{
    if (v->mmio)
        writeb(x, v->mmio + M_CONFIG + off);
    else if (v->io)
        outb((uint16_t)(v->io + L_CONFIG + off), x);
    else if (v->dev)
        writeb(x, v->dev + off);
}

uint32_t vio_cfg32(struct vio *v, int off)
{
    if (v->mmio)
        return readl(v->mmio + M_CONFIG + off);
    if (v->io)
        /* (a byte at a time, as Linux: QEMU gives the parts of a word in its
           own idea of the guest's order, on ppc64 the other one) */
        return inb((uint16_t)(v->io + L_CONFIG + off)) | (uint32_t)inb((uint16_t)(v->io + L_CONFIG + off + 1)) << 8 |
               (uint32_t)inb((uint16_t)(v->io + L_CONFIG + off + 2)) << 16 | (uint32_t)inb((uint16_t)(v->io + L_CONFIG + off + 3)) << 24;
    return v->dev ? readl(v->dev + off) : 0;
}
