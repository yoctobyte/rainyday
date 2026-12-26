/* Rainyday: virtio-input (OASIS virtio 1.2, 5.8): a virtual machine's
   keyboard, mouse or tablet. The device's events are evdev's own and go to
   an input device as they come (dev/input.c); its keys type into the
   screen's console like any keyboard's. The keyboard's lights and suspend
   to RAM: not done. */
#include <stdint.h>
#include "virtio.h"
#include "input.h"
#include "dma.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "asm/barrier.h"

#define VI_TYPE 18
#define NVI     4
#define NEV     64                      /* events the device may be ahead */

/* the configuration: what is asked, then the answer's length and bytes */
#define CFG_SELECT 0
#define CFG_SUBSEL 1
#define CFG_SIZE   2
#define CFG_DATA   8
#define ASK_NAME   0x01
#define ASK_IDS    0x03
#define ASK_BITS   0x11                 /* subsel: the event type */
#define ASK_ABS    0x12                 /* subsel: the axis */

struct event {
    uint16_t type, code;
    uint32_t value;
};

static struct vi {
    struct vio vio;
    struct vq q;
    struct input_dev *in;
    struct event ev[NEV];
} vis[NVI];
static uint8_t qmem[NVI][VQ_MEM] __attribute__((aligned(4096)));
static int nvi;

static int ask(struct vi *v, uint8_t what, uint8_t sub)      /* the answer's length */
{
    vio_cfg8_set(&v->vio, CFG_SELECT, what);
    vio_cfg8_set(&v->vio, CFG_SUBSEL, sub);
    return vio_cfg8(&v->vio, CFG_SIZE);
}

static uint32_t answer(struct vi *v, int off, int bytes)
{
    uint32_t x = 0;
    for (int i = 0; i < bytes; i++)
        x |= (uint32_t)vio_cfg8(&v->vio, CFG_DATA + off + i) << 8 * i;
    return x;
}

static void give(struct vi *v, uint16_t slot)
{
    vq_set(&v->q, slot, dma_addr(&v->ev[slot]), sizeof v->ev[slot], VQ_WRITE, 0);
    vq_give(&v->q, slot);
}

static void vi_irq(void)                /* any of them (a line may be shared) */
{
    for (int i = 0; i < nvi; i++) {
        struct vi *v = &vis[i];
        if (!v->vio.msix)
            vio_isr(&v->vio);
        int got = 0;
        while (v->q.last_used != vq_used_idx(&v->q)) {
            dma_rmb();
            uint32_t n, slot = vq_used_id(&v->q, v->q.last_used, &n);
            v->q.last_used++;
            if (slot >= NEV || slot >= v->q.size)
                continue;
            struct event e = v->ev[slot];
            give(v, (uint16_t)slot);
            got = 1;
            input_event(v->in, to_le16(e.type), to_le16(e.code), (int)to_le32(e.value));
        }
        if (got)
            vio_kick(&v->vio, &v->q);
    }
}

static int start(struct vi *v, uint8_t *mem)
{
    char name[64], where[32];
    if (vio_negotiate(&v->vio, 0) < 0)
        return -1;
    int n = ask(v, ASK_NAME, 0);
    n = n < (int)sizeof name - 1 ? n : (int)sizeof name - 1;
    for (int i = 0; i < n; i++)
        name[i] = (char)vio_cfg8(&v->vio, CFG_DATA + i);
    name[n] = 0;
    int ids = ask(v, ASK_IDS, 0) >= 8;
    uint16_t bus = ids ? (uint16_t)answer(v, 0, 2) : BUS_VIRTUAL, vendor = ids ? (uint16_t)answer(v, 2, 2) : 0;
    uint16_t product = ids ? (uint16_t)answer(v, 4, 2) : 0, version = ids ? (uint16_t)answer(v, 6, 2) : 0;
    if (!(v->in = input_new(name, bus, vendor, product)))
        return -1;
    input_set_name(v->in, name, bus, vendor, product, version);
    static const uint8_t types[] = { EV_KEY, EV_REL, EV_ABS, EV_MSC, EV_SW };
    for (unsigned t = 0; t < sizeof types; t++) {
        int len = ask(v, ASK_BITS, types[t]);
        uint8_t bits[128];
        len = len < (int)sizeof bits ? len : (int)sizeof bits;
        for (int i = 0; i < len; i++)
            bits[i] = vio_cfg8(&v->vio, CFG_DATA + i);
        for (int c = 0; c < len * 8; c++)
            if (bits[c / 8] >> c % 8 & 1) {
                if (types[t] == EV_ABS) {
                    if (c >= 64 || ask(v, ASK_ABS, (uint8_t)c) < 20)
                        continue;
                    struct input_absinfo a = { 0, (int32_t)answer(v, 0, 4), (int32_t)answer(v, 4, 4), (int32_t)answer(v, 8, 4),
                                               (int32_t)answer(v, 12, 4), (int32_t)answer(v, 16, 4) };
                    input_set_abs(v->in, c, &a);
                }
                input_set(v->in, types[t], c);
            }
    }
    if (ask(v, ASK_BITS, EV_REP))
        input_set(v->in, EV_REP, 0);
    vio_irq(&v->vio, vi_irq);
    if (vio_queue(&v->vio, 0, mem, NEV, &v->q) < 0 || input_register(v->in) < 0) {
        vio_irq_off(&v->vio);
        vio_stop(&v->vio);
        return -1;
    }
    vio_where(&v->vio, where, sizeof where);
    kprintf("rainyday: input: %s at %s\n", name, where);
    return 0;
}

/* the device's queue filled and it running, once it counts (vi_irq) */
static void run(struct vi *v)
{
    for (uint16_t i = 0; i < NEV && i < v->q.size; i++)
        give(v, i);
    vio_ready(&v->vio);
    vio_kick(&v->vio, &v->q);
}

static void vi_suspend(void *arg)
{
    struct vi *v = arg;
    vio_stop(&v->vio);
}

static void vi_resume(void *arg)
{
    struct vi *v = arg;
    vio_restart(&v->vio);
    if (vio_negotiate(&v->vio, 0) < 0 || vio_queue(&v->vio, 0, qmem[v - vis], NEV, &v->q) < 0)
        kprintf("virtio-input: not back after the wake\n");
    else
        run(v);
}

static void take(void)                  /* the next one, started: it counts */
{
    struct vi *v = &vis[nvi++];
    if (!v->vio.mmio)
        pci_claim(&v->vio.pci, "virtio-pci");
    vio_set_pm(&v->vio, vi_suspend, vi_resume, v);
    run(v);
}

void virtio_input_init(void)
{
    struct pci_dev d;
    for (int i = 0; nvi < NVI && vio_find(VI_TYPE, i, &d) == 0; i++)
        if (vio_open(&vis[nvi].vio, &d) == 0 && start(&vis[nvi], qmem[nvi]) == 0)
            take();
    for (int i = 0; nvi < NVI && vio_open_mmio(&vis[nvi].vio, VI_TYPE, i) == 0; i++)
        if (start(&vis[nvi], qmem[nvi]) == 0)
            take();
}
