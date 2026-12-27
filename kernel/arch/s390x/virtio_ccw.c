/* Rainyday s390x: the channel subsystem, and virtio over it: the virtio
   specification's 4.3, "Virtio Over Channel I/O"; the subchannels
   and their instructions are the z/Architecture Principles of Operation's.
   It is dev/virtio.h's interface, in the place of dev/virtio.c: no PCI here.

   A subchannel is a device's; a channel program (here one command) is
   started on it and its end seen in its status. Commands are waited for:
   they set a device up, and QEMU does them at once. The queues need none. */
#include <stdint.h>
#include "asm/irq.h"
#include "asm/cpu.h"
#include "../../dev/virtio.h"
#include "../../dev/dma.h"
#include "../../kprintf.h"
#include "../../mm.h"
#include "../../lib/string.h"
#include "s390.h"

/* ---- subchannels ---- */

struct schib {                          /* what STSCH stores: the path part, the status, the model's */
    uint32_t param;
    uint16_t flags;                     /* interruption subclass << 11, 0x80 enabled, 1 a device there */
    uint16_t dev;
    uint8_t masks[4];
    uint16_t mbi;
    uint8_t pom, pam, chpid[8];
    uint32_t more;
    uint32_t scsw[3], model[3];
} __attribute__((aligned(4)));
_Static_assert(sizeof(struct schib) == 52, "schib");

struct irb { uint32_t w[24]; };         /* status flags; address; device and channel status << 16 | the count left */

struct ccw {                            /* a command, format 1 */
    uint8_t cmd, flags;
    uint16_t count;
    uint32_t addr;
} __attribute__((aligned(8)));
#define CCW_SLI 0x20                    /* another length is no error */

#define SCH(n) (0x10000UL | (n))

#define SCH_OP(name, insn, clob) \
static int name(uint64_t sch, void *p) \
{ \
    register uint64_t r1 __asm__("1") = sch; \
    int cc; \
    __asm__ volatile (insn " 0(%2)\n\tipm %0\n\tsrl %0, 28" : "=d"(cc) : "d"(r1), "a"(p) : "cc", "memory"); \
    return cc; \
}
SCH_OP(stsch, "stsch", )
SCH_OP(msch, "msch", )
SCH_OP(tsch, "tsch", )
SCH_OP(ssch, "ssch", )

/* an interruption's status taken (irq.c), so that the next may come */
void css_ack(uint32_t sch)
{
    struct irb irb;
    tsch(SCH(sch), &irb);
}

/* one command on a subchannel; 0, or -1 when the device refuses. Memory it
   names is below 2 GiB: the image's */
static struct ccw prog;
static int run(uint32_t sch, uint8_t cmd, void *data, uint32_t n)
{
    static struct irb irb;
    uint32_t orb[8] __attribute__((aligned(4))) = { 0, 0x00C0FF00, (uint32_t)image_phys(&prog) };       /* format 1, prefetch; any path */
    prog = (struct ccw){ cmd, CCW_SLI, (uint16_t)n, n ? (uint32_t)image_phys(data) : 0 };
    __asm__ volatile ("bcr 14, %%r0" : : : "memory");
    int cc = ssch(SCH(sch), orb);
    for (int i = 0; cc == 1 && i < 100; i++) {  /* (a status waiting: taken first) */
        tsch(SCH(sch), &irb);
        cc = ssch(SCH(sch), orb);
    }
    if (cc)
        return -1;
    for (int i = 0; i < 100000000; i++) {
        if (tsch(SCH(sch), &irb) == 0) {
            uint32_t st = irb.w[2] >> 16;       /* the device's status, the channel's */
            if (st & 0xF3BF)            /* (all but channel end, device end, a length) */
                return -1;
            if (st & 0x0400)            /* device end */
                return 0;
        }
        cpu_relax();
    }
    return -1;
}

/* ---- the devices: found once ---- */

#define C_WRITE_FEAT   0x11
#define C_READ_FEAT    0x12
#define C_SET_VQ       0x13
#define C_WRITE_CONF   0x21
#define C_READ_CONF    0x22
#define C_WRITE_STATUS 0x31
#define C_READ_VQ_CONF 0x32
#define C_RESET        0x33
#define C_SET_IND      0x43
#define C_READ_STATUS  0x72
#define C_SET_REV      0x83
#define C_SENSE_ID     0xE4

#define S_ACK         1
#define S_DRIVER      2
#define S_DRIVER_OK   4
#define S_FEATURES_OK 8

#define NCCW 32
static struct {
    uint16_t sch, dev;
    uint8_t type;
    uint8_t cfg[8], cfg_set;            /* what was written to the configuration's first bytes, a bit each */
    void (*suspend)(void *), (*resume)(void *);         /* (vio_set_pm) */
    void *arg;
} found[NCCW];
static int nfound = -1;

static union {                          /* what commands read and write */
    uint8_t b[256];
    uint16_t h[128];
    uint32_t w[64];
    uint64_t q[32];
} buf __attribute__((aligned(8)));
static uint64_t indicators[NCCW] __attribute__((aligned(8)));   /* a bit for each queue with news, from the highest */

/* which revision of the protocol: the first command of all, or the device
   is one of the legacy kind from then on */
static int revision(uint32_t sch)
{
    for (int rev = 2; rev; rev--) {     /* (2: its status can be read) */
        buf.h[0] = (uint16_t)rev;
        buf.h[1] = 0;
        if (run(sch, C_SET_REV, buf.b, 4) == 0)
            return rev;
    }
    return 0;
}

static void look(void)
{
    struct schib s;
    nfound = 0;
    for (uint32_t n = 0; n < 256 && nfound < NCCW; n++) {
        if (stsch(SCH(n), &s) == 3)     /* (no more of them) */
            break;
        if (!(s.flags & 1))
            continue;
        s.flags = (uint16_t)((s.flags & ~0x3800) | 0x80);       /* enabled, subclass 0 */
        s.param = n;
        if (msch(SCH(n), &s) || run(n, C_SENSE_ID, buf.b, 7) < 0) {
            kprintf("rainyday: channel device %04x does not answer\n", s.dev);
            continue;
        }
        if (buf.b[0] != 0xFF || buf.b[1] != 0x38 || buf.b[2] != 0x32) {
            kprintf("rainyday: channel device %04x: of type %02x%02x, not driven\n", s.dev, buf.b[1], buf.b[2]);
            continue;
        }
        found[nfound].sch = (uint16_t)n;
        found[nfound].dev = s.dev;
        found[nfound].type = buf.b[3];
        if (!revision(n)) {
            kprintf("rainyday: channel device %04x: virtio of the legacy kind only, not driven\n", s.dev);
            continue;
        }
        nfound++;
    }
}

/* ---- dev/virtio.h: struct vio's gsi is the subchannel, mmio_base the
   device's number, msix_vec its place in found[] ---- */

static int set_status(struct vio *v, uint8_t s)
{
    buf.b[0] = s;
    return run(v->gsi, C_WRITE_STATUS, buf.b, 1);
}

static int reset(struct vio *v)
{
    if (run(v->gsi, C_RESET, 0, 0) < 0)
        return -1;
    set_status(v, S_ACK);
    return set_status(v, S_ACK | S_DRIVER);
}

int vio_find(int type, int nth, struct pci_dev *out) { (void)type; (void)nth; (void)out; return -1; }
int vio_open(struct vio *v, const struct pci_dev *d) { (void)v; (void)d; return -1; }
int virtio_mmio_param(const char *s) { (void)s; return -1; }
void virtio_mmio_add(uint64_t base, uint64_t size, uint32_t gsi) { (void)base; (void)size; (void)gsi; }

void vio_set_pm(struct vio *v, void (*suspend)(void *), void (*resume)(void *), void *arg)
{
    found[v->msix_vec].suspend = suspend;
    found[v->msix_vec].resume = resume;
    found[v->msix_vec].arg = arg;
}

void virtio_mmio_suspend(void *keep)    /* (dev/virtio.h; "mmio": what is not on PCI) */
{
    for (int i = 0; i < nfound; i++)
        if (found[i].suspend && (!keep || found[i].arg != keep))
            found[i].suspend(found[i].arg);
}

void virtio_mmio_resume(void)
{
    for (int i = 0; i < nfound; i++)
        if (found[i].resume)
            found[i].resume(found[i].arg);
}

int vio_open_mmio(struct vio *v, int type, int nth)
{
    if (nfound < 0)
        look();
    for (int i = 0; i < nfound; i++) {
        if (found[i].type != type || nth-- > 0)
            continue;
        memset(v, 0, sizeof *v);
        v->gsi = found[i].sch;
        v->mmio_base = found[i].dev;
        v->msix_vec = i;
        return reset(v);
    }
    return -1;
}

void vio_where(struct vio *v, char *b, int n) { ksnprintf(b, (size_t)n, "channel %04x", (unsigned)v->mmio_base); }
void vio_stop(struct vio *v) { run(v->gsi, C_RESET, 0, 0); }
void vio_irq_off(struct vio *v) { (void)v; }

static int set_indicators(struct vio *v)
{
    indicators[v->msix_vec] = 0;
    buf.q[0] = image_phys(&indicators[v->msix_vec]);
    return run(v->gsi, C_SET_IND, buf.b, 8);
}

void vio_restart(struct vio *v)
{
    if (reset(v) == 0)
        set_indicators(v);
}

int64_t vio_negotiate(struct vio *v, uint64_t want)
{
    uint64_t f = 0;
    for (int i = 0; i < 2; i++) {
        buf.w[0] = 0;
        buf.b[4] = (uint8_t)i;
        if (run(v->gsi, C_READ_FEAT, buf.b, 5) < 0)
            return -1;
        f |= (uint64_t)to_le32(buf.w[0]) << 32 * i;
    }
    if (!(f & VIO_F_VERSION_1))
        return -1;
    f &= want | VIO_F_VERSION_1;
    for (int i = 0; i < 2; i++) {
        buf.w[0] = to_le32((uint32_t)(f >> 32 * i));
        buf.b[4] = (uint8_t)i;
        if (run(v->gsi, C_WRITE_FEAT, buf.b, 5) < 0)
            return -1;
    }
    if (set_status(v, S_ACK | S_DRIVER | S_FEATURES_OK) < 0)    /* (refused: an error) */
        return -1;
    buf.b[0] = S_FEATURES_OK;           /* (revision 1 cannot tell) */
    run(v->gsi, C_READ_STATUS, buf.b, 1);
    return buf.b[0] & S_FEATURES_OK ? (int64_t)f : -1;
}

int vio_queue(struct vio *v, int index, uint8_t *mem, uint16_t max, struct vq *q)
{
    buf.h[0] = (uint16_t)index;
    buf.h[1] = 0;
    if (run(v->gsi, C_READ_VQ_CONF, buf.b, 4) < 0 || !buf.h[1])
        return -1;
    uint16_t size = buf.h[1] < max ? buf.h[1] : max;
    memset(mem, 0, VQ_MEM);
    q->index = (uint16_t)index;
    q->size = size;
    q->last_used = 0;
    q->desc = (struct vq_desc *)mem;
    q->avail = (volatile uint16_t *)(mem + 16 * size);
    q->used = mem + ((16 * size + 6 + 2 * size + 4095) & ~4095UL);
    buf.q[0] = dma_addr(q->desc);
    buf.w[2] = 0;
    buf.h[6] = (uint16_t)index;
    buf.h[7] = size;
    buf.q[2] = dma_addr((const void *)q->avail);
    buf.q[3] = dma_addr((const void *)q->used);
    return run(v->gsi, C_SET_VQ, buf.b, 32);
}

void vio_irq(struct vio *v, void (*fn)(void))
{
    irq_register_gsi(v->gsi, fn, 0);
    if (set_indicators(v) < 0)
        kprintf("virtio: channel device %04x: no interrupts\n", (unsigned)v->mmio_base);
}

void vio_ready(struct vio *v)
{
    set_status(v, S_ACK | S_DRIVER | S_FEATURES_OK | S_DRIVER_OK);
}

void vio_kick(struct vio *v, struct vq *q)      /* a call to the hypervisor */
{
    register uint64_t what __asm__("1") = 3, sch __asm__("2") = SCH(v->gsi), queue __asm__("3") = q->index, cookie __asm__("4") = 0;
    dma_wmb();
    __asm__ volatile ("diag %%r2, %%r4, 0x500" : "+d"(sch) : "d"(what), "d"(queue), "d"(cookie) : "cc", "memory");
}

uint8_t vio_isr(struct vio *v)
{
    return __atomic_exchange_n(&indicators[v->msix_vec], 0, __ATOMIC_SEQ_CST) != 0;
}

/* (the configuration is read from its start on) */
static void config(struct vio *v, int n)
{
    memset(&buf, 0, sizeof buf);
    if (n <= (int)sizeof buf)
        run(v->gsi, C_READ_CONF, buf.b, (uint32_t)n);
}

uint8_t vio_cfg8(struct vio *v, int off)
{
    config(v, off + 1);
    return off < (int)sizeof buf ? buf.b[off] : 0;
}

uint32_t vio_cfg32(struct vio *v, int off)
{
    config(v, off + 4);
    return off <= (int)sizeof buf - 4 ? to_le32(buf.w[off / 4]) : 0;
}

/* (and written so: the bytes before it again. As they were written, not as
   they read: virtio-input's question reads 0 while it has no answer, as
   between its two halves) */
void vio_cfg8_set(struct vio *v, int off, uint8_t x)
{
    int f = v->msix_vec;
    config(v, off + 1);
    if (off < (int)sizeof buf) {
        for (int i = 0; i < off && i < 8; i++)
            if (found[f].cfg_set >> i & 1)
                buf.b[i] = found[f].cfg[i];
        buf.b[off] = x;
        if (off < 8) {
            found[f].cfg[off] = x;
            found[f].cfg_set |= (uint8_t)(1 << off);
        }
        run(v->gsi, C_WRITE_CONF, buf.b, (uint32_t)off + 1);
    }
}
