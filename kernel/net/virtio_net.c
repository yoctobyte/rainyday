/* Rainyday: virtio-net, on either virtio PCI transport (dev/virtio.c).
   Queue 0 receives, queue 1 sends. The rings and the buffers live in the
   kernel image, which is physically contiguous. */
#include <stdint.h>
#include "net.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/virtio.h"
#include "../mm.h"
#include "../dev/dma.h"
#include "asm/io.h"
#include "asm/barrier.h"
#include "asm/cpu.h"
#include "../dev/pci.h"
#include "../fs.h"

#define F_MAC              (1u << 5)
#define F_ANY_LAYOUT       (1u << 27)

#define QMAX 256
#define BUFSZ 2048

static uint8_t qmem[2][VQ_MEM] __attribute__((aligned(4096)));
static uint8_t rxbuf[QMAX][BUFSZ] __attribute__((aligned(16)));
static uint8_t txbuf[QMAX][BUFSZ] __attribute__((aligned(16)));
static struct vq rxq, txq;
static uint16_t tx_free_head, tx_nfree;
static uint16_t nbuf;                   /* the descriptors used: the ring's size, at most QMAX */
static struct vio vio;
static int up;
/* struct virtio_net_hdr: 10 bytes on a legacy device (no mergeable
   buffers), 12 on a 1.x one (num_buffers is always there) */
static unsigned hdrlen;

static void rx_post(uint16_t id)
{
    rxq.desc[id].addr = dma_addr(rxbuf[id]);
    rxq.desc[id].len = BUFSZ;
    rxq.desc[id].flags = VQ_WRITE;
    uint16_t idx = rxq.avail[1];
    rxq.avail[2 + idx % rxq.size] = id;
    dma_wmb();
    rxq.avail[1] = (uint16_t)(idx + 1);
}

/* sent frames: their descriptors are free again (no more than there are:
   the device's index is not trusted) */
static void tx_reclaim(void)
{
    while (tx_nfree < nbuf) {
        uint16_t used_idx = *(volatile uint16_t *)(txq.used + 2);
        if (txq.last_used == used_idx)
            break;
        txq.last_used++;
        tx_nfree++;
    }
}

static struct netdev *ndev;

static int live, in_irq;                /* (a device let go: its handler waited out, a shared line ignored) */
static int line_irq = -1;               /* the legacy line registered (taken again: not twice) */

static void net_irq_body(void);

static void net_irq(void)
{
    __atomic_add_fetch(&in_irq, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&live, __ATOMIC_SEQ_CST))
        net_irq_body();
    __atomic_sub_fetch(&in_irq, 1, __ATOMIC_SEQ_CST);
}

static void net_irq_body(void)
{
    if (!vio.msix)
        vio_isr(&vio);                  /* reading acknowledges */
    /* received frames: a queue's worth at most per interrupt (a device that
       keeps moving its used index would keep the handler here forever) */
    int posted = 0;
    for (uint32_t budget = rxq.size; budget > 0; budget--) {
        uint16_t used_idx = *(volatile uint16_t *)(rxq.used + 2);
        if (rxq.last_used == used_idx)
            break;
        volatile uint32_t *e = (volatile uint32_t *)(rxq.used + 4 + 8 * (rxq.last_used % rxq.size));
        uint32_t id = e[0], len = e[1];
        rxq.last_used++;
        if (id >= nbuf)                 /* (the device's word: not one of ours) */
            continue;
        if (len > hdrlen && len <= BUFSZ && ndev)
            net_rx(ndev, rxbuf[id] + hdrlen, len - hdrlen);
        rx_post((uint16_t)id);
        posted = 1;
    }
    if (posted)
        vio_kick(&vio, &rxq);
    tx_reclaim();
}

static int virtio_send(struct netdev *dev, const void *frame, size_t len)
{
    if (!up || len > BUFSZ - hdrlen)
        return -1;
    if (tx_nfree == 0)
        tx_reclaim();
    if (tx_nfree == 0)
        return -1;
    uint16_t id = tx_free_head;
    tx_free_head = (uint16_t)((tx_free_head + 1) % nbuf);
    tx_nfree--;
    memset(txbuf[id], 0, hdrlen);
    memcpy(txbuf[id] + hdrlen, frame, len);
    txq.desc[id].addr = dma_addr(txbuf[id]);
    txq.desc[id].len = (uint32_t)(len + hdrlen);
    txq.desc[id].flags = 0;
    uint16_t idx = txq.avail[1];
    txq.avail[2 + idx % txq.size] = id;
    dma_wmb();
    txq.avail[1] = (uint16_t)(idx + 1);
    vio_kick(&vio, &txq);
    dev->tx_packets++;
    dev->tx_bytes += len;
    return 0;
}

static uint64_t want_features;
static int net_release(void *arg);

/* the queues set up and the receive buffers given (at boot, and after a wake) */
static int start(void)
{
    if (vio_queue(&vio, 0, qmem[0], QMAX, &rxq) < 0 || vio_queue(&vio, 1, qmem[1], QMAX, &txq) < 0)
        return -1;
    tx_free_head = 0;
    tx_nfree = nbuf;
    for (uint16_t i = 0; i < nbuf; i++)
        rx_post(i);
    return 0;
}

static void net_suspend(void *arg)
{
    (void)arg;
    up = 0;
    vio_stop(&vio);
}

static void net_resume(void *arg)
{
    (void)arg;
    vio_restart(&vio);
    if (vio_negotiate(&vio, want_features) < 0 || start() < 0) {
        kprintf("virtio-net: not back after the wake\n");
        return;
    }
    up = 1;
    vio_ready(&vio);
    vio_kick(&vio, &rxq);
}

/* the device driven: its features, interrupt, queues, interface */
static int take(const struct pci_dev *d)
{
    int pci = d != 0;
    if (pci && vio_open(&vio, d) < 0)
        return -1;
    if (!pci && vio_open_mmio(&vio, 1, 0) < 0)
        return -1;
    want_features = F_MAC | F_ANY_LAYOUT;
    int64_t features = vio_negotiate(&vio, want_features);
    if (features < 0) {
        kprintf("virtio-net: the device refused the features\n");
        return -1;
    }
    hdrlen = vio.io ? 10 : 12;
    if (!pci || vio.io || line_irq < 0 || line_irq != vio.pci.irq) {
        vio_irq(&vio, net_irq);         /* (a line already registered for it: not again) */
        if (pci && !vio.msix)
            line_irq = vio.pci.irq;
    } else if (!vio.io && pci_msix_vec(&vio.pci, net_irq, &vio.msix_vec)) {
        vio.msix = 1;
    }
    if (vio_queue(&vio, 0, qmem[0], QMAX, &rxq) < 0 || vio_queue(&vio, 1, qmem[1], QMAX, &txq) < 0) {
        kprintf("virtio-net: bad queue size (more than %d)\n", VQ_MAXSIZE);
        return -1;
    }
    /* (one count for both: a legacy device's two rings may differ) */
    nbuf = rxq.size < txq.size ? rxq.size : txq.size;
    if (nbuf > QMAX)
        nbuf = QMAX;
    tx_free_head = 0;
    tx_nfree = nbuf;
    if (!(ndev = netdev_new("eth")))
        return -1;
    if (pci) {
        ksnprintf(ndev->slot, sizeof ndev->slot, "0000:%02x:%02x.%x", d->bus, d->dev, d->fn);
        pci_claim(d, "virtio-pci");
        pci_set_pm(d, net_suspend, net_resume, 0);
        pci_set_release(d, net_release, 0);
    }
    for (int i = 0; i < 6; i++)
        ndev->mac[i] = (features & F_MAC) ? vio_cfg8(&vio, i) : (uint8_t)"\x52\x54\x00\x12\x34\x56"[i];
    ndev->send = virtio_send;
    for (uint16_t i = 0; i < nbuf; i++)
        rx_post(i);
    up = 1;
    __atomic_store_n(&live, 1, __ATOMIC_SEQ_CST);
    vio_ready(&vio);
    vio_kick(&vio, &rxq);
    char where[24];
    vio_where(&vio, where, sizeof where);
    const uint8_t *m = ndev->mac;
    kprintf("rainyday: %s: virtio-net at %s (%s, %s), mac %02x:%02x:%02x:%02x:%02x:%02x\n", ndev->name,
            where, vio.io ? "legacy" : "1.x", vio.msix ? "MSI-X" : vio.mmio ? "its GSI" : "its interrupt line",
            m[0], m[1], m[2], m[3], m[4], m[5]);
    return 0;
}

/* let go (an eject, sysfs's unbind): the device reset (no more DMA), its
   handler waited out, MSI-X freed, the interface gone */
static int net_release(void *arg)
{
    (void)arg;
    up = 0;
    vio_stop(&vio);
    __atomic_store_n(&live, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&in_irq, __ATOMIC_SEQ_CST))
        cpu_relax();
    vio_irq_off(&vio);
    pci_write32(&vio.pci, 0x04, pci_read32(&vio.pci, 0x04) & 0xFFF8u);
    kprintf("rainyday: %s: let go\n", ndev->name);
    sysfs_net_remove(ndev);
    netdev_free(ndev);
    ndev = 0;
    return 0;
}

/* a virtio-net hot-added: taken when none is (one at a time here) */
static int hot_probe(const struct pci_dev *d)
{
    if (ndev || d->vendor != 0x1AF4 || (d->device != 0x1000 && d->device != 0x1041) || take(d) < 0)
        return -1;
    sysfs_net_add(ndev);
    return 0;
}

int virtio_net_init(void)
{
    struct pci_dev d;
    pci_hot_driver(hot_probe);
    if (vio_find(1, 0, &d) == 0 && take(&d) == 0)
        return 0;
    return take(0);                     /* (virtio-mmio: microvm's) */
}
