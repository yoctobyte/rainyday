/* Rainyday aarch64: message interrupts on a GICv3: its Interrupt Translation
   Service (ARM IHI 0069, chapter 5). A device writes an event number to the
   ITS's one register; the ITS knows the device by the ID the bus gives it
   and looks both up: device -> its table of events -> an LPI (an interrupt
   whose settings lie in memory, numbered from 8192) and a collection, that
   is, a CPU. Here all go to the boot CPU, as the shared ones do (gic.c),
   and an LPI's event number is its place among them, for every device.

   So a device can only raise the LPIs mapped for it: an event of another's
   finds nothing in its own table. The tables are the kernel's memory; an ITS
   that does not snoop the caches gets them cleaned after each write. */
#include <stdint.h>
#include "asm/io.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../errno.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "arm64.h"

#define GITS_CTLR       0x0000          /* 0 on, 31 quiescent */
#define GITS_TYPER      0x0008
#define GITS_CBASER     0x0080
#define GITS_CWRITER    0x0088
#define GITS_CREADR     0x0090
#define GITS_BASER      0x0100
#define GITS_TRANSLATER 0x10040

#define GICR_CTLR       0x0000          /* 0 LPIs on */
#define GICR_TYPER      0x0008
#define GICR_PROPBASER  0x0070
#define GICR_PENDBASER  0x0078

#define LPI_BITS        14              /* INTIDs of 14 bits: 8192 LPIs, the fewest there can be */
#define EVENT_BITS      6
#define PRIORITY        0xA0            /* (gic.c's) */
_Static_assert(1 << EVENT_BITS == NLPI, "an event for each LPI");

#define VALID           (1UL << 63)
#define SHARE_INNER     (1UL << 10)
#define SHARE_MASK      (3UL << 10)

static volatile uint8_t *its;
static uint64_t its_pa, rdbase;         /* the boot CPU's redistributor, as the commands name it */
static uint8_t *prop;                   /* a byte per LPI: priority, 1 on */
static uint64_t *queue;                 /* a page of commands, 32 bytes each */
static uint32_t tail;
static int dead;                        /* the ITS stopped taking commands */
static int device_bits;
static struct { int used; uint32_t id; uint64_t itt; } devs[64];      /* the devices with a table of events */
static struct { int mapped; uint32_t dev; } events[NLPI];

static void clean(const void *p, uint64_t n)    /* out to memory */
{
    uint64_t line = 4UL << (read_sysreg(ctr_el0) >> 16 & 0xF);
    for (uint64_t a = (uint64_t)p & ~(line - 1); a < (uint64_t)p + n; a += line)
        __asm__ volatile ("dc cvac, %0" : : "r"(a) : "memory");
    dsb_sy();
}

/* a table's address register: write-back and shared if it can be, else
   not cached (inner attribute's shift differs by register) */
static uint64_t set_base(volatile uint8_t *r, uint64_t v, int inner)
{
    writeq(v | 7UL << inner | SHARE_INNER, r);
    uint64_t got = readq(r);
    if (!(got & SHARE_MASK)) {
        writeq(v | 1UL << inner, r);
        got = readq(r);
    }
    return got;
}

static int command(uint64_t a, uint64_t b, uint64_t c)
{
    if (dead)
        return -EIO;
    uint64_t *q = queue + tail / 8;
    q[0] = a;
    q[1] = b;
    q[2] = c;
    q[3] = 0;
    clean(q, 32);
    tail = (tail + 32) % PAGE_SIZE;
    writeq(tail, its + GITS_CWRITER);
    for (int i = 0; i < 10000000; i++) {        /* (one at a time: they are rare) */
        uint64_t at = readq(its + GITS_CREADR);
        if (at & 1)
            break;                      /* (stalled at an error) */
        if (at == tail)
            return 0;
        __asm__ volatile ("yield");
    }
    dead = 1;
    kprintf("rainyday: GIC ITS: command %#llx not taken: no more message interrupts\n", (unsigned long long)(a & 0xFF));
    return -EIO;
}

static int sync(void) { return command(0x05, 0, rdbase); }

static struct { uint64_t pa, bytes; } tabs[8];
static volatile uint8_t *rd;            /* the boot CPU's redistributor */
static uint64_t props, pend, queue_pa;

/* the ITS's own tables: of devices, of collections (again after a reset: the same memory, empty) */
static int tables(void)
{
    for (int i = 0; i < 8; i++) {
        volatile uint8_t *r = its + GITS_BASER + 8 * i;
        uint64_t v = readq(r);
        int type = v >> 56 & 7, entry = (int)(v >> 48 & 31) + 1;
        if (type != 1 && type != 4)
            continue;
        uint64_t bytes = type == 1 ? (uint64_t)entry << device_bits : (uint64_t)entry;
        /* the largest page it takes (4, 16, 64 KiB) */
        int ps = 2;
        for (; ps > 0; ps--) {
            writeq((uint64_t)ps << 8, r);
            if ((readq(r) >> 8 & 3) == (uint64_t)ps)
                break;
        }
        uint64_t page = 4096UL << (2 * ps), n = (bytes + page - 1) / page;
        if (n > 256)
            return -1;
        uint64_t pa = tabs[i].pa ? tabs[i].pa : frames_alloc_contig(n * page / PAGE_SIZE, 65536);
        if (!pa || pa >> 48 || (tabs[i].pa && tabs[i].bytes != n * page))
            return -1;
        tabs[i].pa = pa;
        tabs[i].bytes = n * page;
        memset(P2V(pa), 0, n * page);
        clean(P2V(pa), n * page);
        if (!(set_base(r, VALID | pa | (uint64_t)ps << 8 | (n - 1), 59) & VALID))
            return -1;
    }
    return 0;
}

/* both on, with their memory: no LPI pending, no device known */
static int start(void)
{
    clean(prop, (1u << LPI_BITS) - LPI_FIRST);
    memset(P2V(pend), 0, 65536);
    clean(P2V(pend), 65536);
    set_base(rd + GICR_PROPBASER, props | (LPI_BITS - 1), 7);
    set_base(rd + GICR_PENDBASER, pend | 1UL << 62, 7);
    writel(readl(rd + GICR_CTLR) | 1, rd + GICR_CTLR);
    dsb_sy();
    if (tables() < 0)
        return -1;
    set_base(its + GITS_CBASER, VALID | queue_pa, 59);
    writeq(0, its + GITS_CWRITER);
    tail = 0;
    writel(readl(its + GITS_CTLR) | 1, its + GITS_CTLR);
    return command(0x09, 0, VALID | rdbase) < 0 || command(0x0D, 0, 0) < 0 || sync() < 0 ? -1 : 0;     /* MAPC 0, INVALL */
}

/* both off: neither reads or writes its tables after this. A redistributor
   may refuse (the architecture lets it) */
int its_stop(void)
{
    writel(readl(its + GITS_CTLR) & ~1u, its + GITS_CTLR);
    for (int i = 0; i < 10000000 && !(readl(its + GITS_CTLR) >> 31); i++)
        __asm__ volatile ("yield");
    writel(readl(rd + GICR_CTLR) & ~1u, rd + GICR_CTLR);
    dsb_sy();
    for (int i = 0; i < 10000000 && (readl(rd + GICR_CTLR) >> 3 & 1); i++)     /* RWP: done writing */
        __asm__ volatile ("yield");
    return !(readl(its + GITS_CTLR) >> 31) || (readl(rd + GICR_CTLR) & 1) ? -1 : 0;
}

static int map_dev(int k)               /* MAPD: its events' table, empty */
{
    memset(P2V(devs[k].itt), 0, PAGE_SIZE);
    clean(P2V(devs[k].itt), PAGE_SIZE);
    return command(0x08 | (uint64_t)devs[k].id << 32, EVENT_BITS - 1, VALID | devs[k].itt);
}

static int map_event(int i)             /* MAPTI, collection 0 */
{
    return command(0x0A | (uint64_t)events[i].dev << 32, (uint64_t)i | (uint64_t)(LPI_FIRST + i) << 32, 0);
}

void its_resume(void)
{
    dead = 0;
    int r = its_stop() < 0 ? -1 : start();
    for (int k = 0; r == 0 && k < (int)(sizeof devs / sizeof devs[0]); k++)
        r = devs[k].used ? map_dev(k) : 0;
    for (int i = 0; r == 0 && i < NLPI; i++)
        r = events[i].mapped ? map_event(i) : 0;
    if (r < 0 || command(0x0D, 0, 0) < 0 || sync() < 0)
        kprintf("rainyday: GIC ITS: not back: no message interrupts\n");
}

/* found, set up, with redist the boot CPU's redistributor (at redist_pa);
   0: message interrupts work */
int its_init(volatile uint8_t *redist, uint64_t redist_pa)
{
    int node = fdt_find(0, "arm,gic-v3-its");
    uint64_t size, type = readq(redist + GICR_TYPER);
    if (node < 0 || !(type & 1) || fdt_reg(node, 0, &its_pa, &size) < 0 || !(its = ioremap(its_pa, size)))
        return -1;
    rd = redist;
    if (its_stop() < 0) {               /* (should the loader have used them) */
        kprintf("rainyday: GIC ITS: in use by the loader, left alone\n");
        return -1;
    }
    uint64_t t = readq(its + GITS_TYPER);
    device_bits = (int)(t >> 13 & 31) + 1;
    if (device_bits > 16)
        device_bits = 16;               /* (a PCI function's number) */
    if ((t >> 8 & 31) + 1 < EVENT_BITS)
        return -1;

    /* the LPIs' settings and the boot CPU's pending bits */
    props = frames_alloc_contig(((1u << LPI_BITS) - LPI_FIRST) / PAGE_SIZE, PAGE_SIZE);
    pend = frames_alloc_contig(65536 / PAGE_SIZE, 65536);
    queue_pa = frames_alloc_contig(1, 65536);
    if (!props || !pend || !queue_pa)
        return -1;
    prop = P2V(props);
    queue = P2V(queue_pa);
    for (int i = 0; i < NLPI; i++)
        prop[i] = PRIORITY | 2;
    rdbase = t >> 19 & 1 ? redist_pa : (type >> 8 & 0xFFFF) << 16;
    return start();
}

/* the LPI's setting, read again by the redistributor */
static int enable(int i, int on)
{
    prop[i] = (uint8_t)(PRIORITY | 2 | on);
    clean(&prop[i], 1);
    return command(0x0C | (uint64_t)events[i].dev << 32, (uint64_t)i, 0);      /* INV */
}

void its_unmap(int lpi)
{
    int i = lpi - LPI_FIRST;
    if (i < 0 || i >= NLPI || !events[i].mapped)
        return;
    enable(i, 0);
    command(0x0F | (uint64_t)events[i].dev << 32, (uint64_t)i, 0);     /* DISCARD: not pending either */
    sync();
    events[i].mapped = 0;
}

/* lpi for device dev alone; the message that raises it */
int its_map(uint32_t dev, int lpi, uint64_t *address, uint32_t *data)
{
    int i = lpi - LPI_FIRST, k, slot = -1;
    if (i < 0 || i >= NLPI || dev >> device_bits)
        return -EINVAL;
    its_unmap(lpi);                     /* (a message asked for twice) */
    for (k = 0; k < (int)(sizeof devs / sizeof devs[0]); k++) {
        if (devs[k].used && devs[k].id == dev)
            break;
        if (!devs[k].used && slot < 0)
            slot = k;
    }
    if (k == (int)(sizeof devs / sizeof devs[0])) {
        /* its table of events: 64 of at most 16 bytes; kept, should it come again */
        uint64_t itt = slot >= 0 ? frames_alloc_contig(1, PAGE_SIZE) : 0;
        if (!itt)
            return -ENOMEM;
        devs[slot].id = dev;
        devs[slot].itt = itt;
        if (map_dev(slot) < 0)
            return -EIO;
        devs[slot].used = 1;
    }
    events[i].dev = dev;
    if (map_event(i) < 0)
        return -EIO;
    events[i].mapped = 1;
    if (enable(i, 1) < 0 || sync() < 0)
        return -EIO;
    *address = its_pa + GITS_TRANSLATER;
    *data = (uint32_t)i;
    return 0;
}
