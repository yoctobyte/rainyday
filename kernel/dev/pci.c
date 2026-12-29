/* Rainyday: PCI devices: finding them, their capabilities, BARs and
   interrupts. The arch provides configuration-space access and the MSI
   message (asm/pci.h). */
#include <stdint.h>
#include "pci.h"
#include "asm/pci.h"
#include "asm/irq.h"
#include "asm/io.h"
#include "../mm.h"
#include "../acpi/acpi.h"
#include "../multiboot.h"
#include "../kprintf.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../errno.h"

static uint32_t cfg(const struct pci_dev *d, uint8_t off)
{
    return pci_cfg_read32(d->bus, d->dev, d->fn, off);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    return cfg(d, off);
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    pci_cfg_write32(d->bus, d->dev, d->fn, off, v);
}

/* pci=off on the command line, or no configuration space (Firecracker) */
static int present = -1;                /* -1: not looked yet */

void pci_disable(void)
{
    present = 0;
}

int pci_present(void)
{
    if (present < 0)
        present = pci_cfg_present();
    return present;
}

static void fill(struct pci_dev *out, int bus, int dev, int fn, uint32_t id);

/* vfio-pci.ids=: devices kept from the kernel's drivers, for the device
   gate (dev/vfio.c); the finders below never return them */
#define NRESERVE 8
#define ANY 0xFFFFFFFFu
/* vfio-pci.ids= entries, as Linux's vfio-pci takes them: each field
   ANY (ffffffff) for any; class compared under its mask */
static struct { uint32_t vendor, device, subvendor, subdevice, class, mask; } reserved_ids[NRESERVE];
static int nreserved;

/* up to 8 hex digits; how many */
static int hex(const char *s, uint32_t *v)
{
    uint32_t x = 0;
    int i = 0;
    for (; i < 8; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        x = x * 16 + (uint32_t)d;
    }
    *v = x;
    return i;
}

/* "VENDOR:DEVICE[:SUBVENDOR[:SUBDEVICE[:CLASS[:CLASS_MASK]]]][,...]", hex;
   ffffffff for any (e.g. ffffffff:ffffffff:ffffffff:ffffffff:0c0330:ffffff,
   every xHCI controller); -1: not understood */
int pci_reserve_ids(const char *s)
{
    while (*s) {
        if (nreserved == NRESERVE)
            return -1;
        uint32_t f[6] = { ANY, ANY, ANY, ANY, 0, 0 };
        int k = 0;
        for (; k < 6; k++) {
            int n = hex(s, &f[k]);
            if (n == 0)
                return -1;
            s += n;
            if (*s != ':')
                break;
            s++;
        }
        if (k < 1 || k == 6)
            return -1;
        if (f[0] != ANY)
            f[0] &= 0xFFFF;
        if (f[1] != ANY)
            f[1] &= 0xFFFF;
        reserved_ids[nreserved].vendor = f[0];
        reserved_ids[nreserved].device = f[1];
        reserved_ids[nreserved].subvendor = f[2];
        reserved_ids[nreserved].subdevice = f[3];
        reserved_ids[nreserved].class = f[4];
        reserved_ids[nreserved].mask = f[5];
        nreserved++;
        if (*s == ',')
            s++;
        else if (*s)
            return -1;
    }
    return 0;
}

static int field_is(uint32_t want, uint32_t have) { return want == ANY || want == have; }

static int reserved(int bus, int dev, int fn, uint32_t id)
{
    for (int i = 0; i < nreserved; i++) {
        if (!field_is(reserved_ids[i].vendor, id & 0xFFFF) || !field_is(reserved_ids[i].device, id >> 16))
            continue;
        uint32_t sub = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x2C);
        uint32_t cls = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
        if (field_is(reserved_ids[i].subvendor, sub & 0xFFFF) && field_is(reserved_ids[i].subdevice, sub >> 16)
            && ((cls ^ reserved_ids[i].class) & reserved_ids[i].mask) == 0)
            return 1;
    }
    return 0;
}

/* The functions there are, found once (Linux enumerates the bus once
   too): every lookup used to walk all 256 buses by configuration space,
   and in a virtual machine each read traps; e1000 alone, asking for each
   of its 47 models, took 14 s of every boot. A device whose header says
   it has one function is taken at function 0 only, since some answer at
   every function number. */
#define NFUNC 256
static struct { uint8_t bus, dev, fn; uint32_t id, cls; } funcs[NFUNC];
static int nfuncs = -1;

static int is_bridge(int bus, int dev, int fn)
{
    return (pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x0C) >> 16 & 0x7F) != 0;
}

static uint64_t mem_lo = 0xFEC00000u, io_end = 0xC000;   /* below every memory BAR (under 4 GiB), past every I/O one: hotplug's go there */
static void bars_seen(int bus, int dev, int fn);

static void scan(void)
{
    if (nfuncs >= 0)
        return;
    nfuncs = 0;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                if (nfuncs < NFUNC) {
                    funcs[nfuncs].bus = (uint8_t)bus;
                    funcs[nfuncs].dev = (uint8_t)dev;
                    funcs[nfuncs].fn = (uint8_t)fn;
                    funcs[nfuncs].id = id;
                    funcs[nfuncs].cls = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
                    nfuncs++;
                    bars_seen(bus, dev, fn);
                }
                if (fn == 0 && !(pci_cfg_read32((uint8_t)bus, (uint8_t)dev, 0, 0x0C) & 0x800000u))
                    break;              /* (header type bit 7 clear: a single function) */
            }
}

#define EACH_FUNC(i) for (int i = (scan(), 0); i < nfuncs; i++)

/* the nth device reserved for the gate, in bus order */
int pci_find_reserved(int nth, struct pci_dev *out)
{
    if (!pci_present() || !nreserved)
        return -1;
    EACH_FUNC(i)
        if (funcs[i].id != ANY && reserved(funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id) && nth-- == 0) {
            fill(out, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
            return 0;
        }
    return -1;
}

/* the nth (from 0) function there is, any kind, in bus order (a device
   whose header says it has one function: only that one, since some
   answer at every function number) */
int pci_nth(int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    EACH_FUNC(i)
        if (nth-- == 0) {
            fill(out, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
            return 0;
        }
    return -1;
}

/* ---- hotplug (ACPI's slot Notify, ticket 0067) ----
   A function that came is added in bus order's end (or where it was, if
   it was there before and left), so each one's place (pci_nth, sysfs's
   files) never moves; one that left keeps its place, its id all ones,
   which no finder matches. Its BARs are given addresses past every BAR
   there is (the firmware gave none: QEMU's and real slots alike), memory
   below the I/O APIC's window, I/O from 0xC000; decoding stays off until
   a driver turns it on. */
static int16_t group_of[NFUNC];
static int ngroups = -1;                /* -1: not made (no IOMMU) */

/* where its BARs end, seen once at the first scan (sizing one turns its
   decoding off for a moment: not done to a device a driver may be using) */
static void bars_seen(int bus, int dev, int fn)
{
    struct pci_dev d;
    fill(&d, bus, dev, fn, pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0));
    int nbars = is_bridge(bus, dev, fn) ? 2 : 6;
    for (int j = 0; j < nbars; j++) {
        uint32_t raw = pci_bar(&d, j);
        int io = raw & 1, wide = !io && (raw & 6) == 4;
        uint64_t base = io ? (raw & ~3u) : pci_bar_addr(&d, j);
        if (base) {
            uint64_t e = base + pci_bar_size(&d, j);
            if (io && e > io_end && e <= 0x10000)
                io_end = e;
            else if (!io && base < mem_lo && base >= 0x10000000u)
                mem_lo = base;
        }
        j += wide;
    }
}

/* the lowest a memory BAR may go: past RAM and everything the firmware
   reserved below 4 GiB (ECAM's window too) */
static uint64_t mem_floor(void)
{
    uint64_t f = 0x10000000u;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t e = boot.mmap[i].addr + boot.mmap[i].len;
        if (boot.mmap[i].addr < mem_lo && e > f)
            f = e;
    }
    return f;
}

/* behind a bridge: its windows (the firmware's: hotplug ports get them),
   filled from their bottom, again from there once the bus is empty */
static uint64_t win_next[256][2];       /* [bus][io]: 0 until used */

static int bridge_window(int bus, int io, int pref, uint64_t *base, uint64_t *limit)
{
    EACH_FUNC(i) {
        if (funcs[i].id == ANY || !is_bridge(funcs[i].bus, funcs[i].dev, funcs[i].fn) ||
            (int)(pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18) >> 8 & 0xFF) != bus)
            continue;
        uint32_t v = pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, io ? 0x1C : pref ? 0x24 : 0x20);
        if (!io && pref && pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x28))
            return -1;                  /* (above 4 GiB: not for the BARs placed here) */
        if (io) {
            *base = (v & 0xF0u) << 8;
            *limit = ((v >> 8) & 0xF0u) << 8 | 0xFFF;
        } else {
            *base = (uint64_t)(v & 0xFFF0u) << 16;
            *limit = (uint64_t)(v >> 16 & 0xFFF0u) << 16 | 0xFFFFF;
        }
        return *base < *limit ? 0 : -1;
    }
    return -2;                          /* (no bridge leads there: the root bus) */
}

static int bus_in_use(int bus)
{
    EACH_FUNC(i)
        if (funcs[i].bus == bus && funcs[i].id != ANY)
            return 1;
    return 0;
}

/* room for size bytes (aligned to align) on bus: in the window of the
   bridge leading there (filled from its bottom), else past the firmware's
   (memory downward from below its lowest BAR, I/O upward); 0: placed */
static int place(int bus, int io, int pref, uint64_t size, uint64_t align, uint64_t *at)
{
    uint64_t base, limit;
    int w = bridge_window(bus, io, 0, &base, &limit);
    if (w == -1 && pref)
        w = bridge_window(bus, io, 1, &base, &limit);
    if (w == -2) {
        if (io) {
            *at = (io_end + align - 1) & ~(align - 1);
            if (*at + size > 0x10000)
                return -1;
            io_end = *at + size;
        } else {
            if (size > mem_lo)
                return -1;
            *at = (mem_lo - size) & ~(align - 1);
            if (*at < mem_floor())
                return -1;
            mem_lo = *at;
        }
        return 0;
    }
    uint64_t from = win_next[bus][io] > base ? win_next[bus][io] : base;
    *at = (from + align - 1) & ~(align - 1);
    if (w != 0 || *at + size - 1 > limit)
        return -1;
    win_next[bus][io] = *at + size;
    return 0;
}

static void assign_bars(const struct pci_dev *d)
{
    int nbars = is_bridge(d->bus, d->dev, d->fn) ? 0 : 6;   /* (a bridge's windows: bridge_setup's) */
    for (int j = 0; j < nbars; j++) {
        uint32_t raw = pci_bar(d, j);
        uint64_t size = pci_bar_size(d, j);
        int io = raw & 1, wide = !io && (raw & 6) == 4, pref = !io && (raw & 8);
        if (!size || (io ? raw & ~3u : pci_bar_addr(d, j))) {
            j += wide;
            continue;                   /* (none, or it has one) */
        }
        uint64_t at;
        if (place(d->bus, io, pref, size, size, &at) < 0) {
            kprintf("pci: %02x:%02x.%x BAR%d (%llu bytes): no room\n", d->bus, d->dev, d->fn, j,
                    (unsigned long long)size);
        } else {
            pci_write32(d, (uint8_t)(0x10 + 4 * j), (uint32_t)at | (raw & (io ? 3u : 0xFu)));
            if (wide)
                pci_write32(d, (uint8_t)(0x14 + 4 * j), (uint32_t)(at >> 32));
        }
        j += wide;
    }
}

/* the bus behind a bridge function (-1: none, or not a bridge) */
int pci_secondary(const struct pci_dev *d)
{
    if ((pci_read32(d, 0x0C) >> 16 & 0x7F) != 1)
        return -1;
    int sec = (int)(pci_read32(d, 0x18) >> 8 & 0xFF);
    return sec ? sec : -1;
}

/* is bus number b taken, for a bridge on bus parent: a function on it,
   or in the range of a bridge numbered past parent (its ancestors' ranges
   hold b too: their secondary is parent or below) */
static int bus_taken(int b, int parent)
{
    EACH_FUNC(i) {
        if (funcs[i].id == ANY)
            continue;
        if (funcs[i].bus == b)
            return 1;
        if (is_bridge(funcs[i].bus, funcs[i].dev, funcs[i].fn)) {
            uint32_t r = pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18);
            int sec = (int)(r >> 8 & 0xFF), sub = (int)(r >> 16 & 0xFF);
            if (sec > parent && b >= sec && b <= sub)
                return 1;
        }
    }
    return 0;
}

/* how far the bridge leading to bus may number (255: the root bus) */
static int bus_limit(int bus)
{
    if (bus == 0)
        return 255;                     /* (and a bridge not numbered yet reads secondary 0) */
    EACH_FUNC(i)
        if (funcs[i].id != ANY && is_bridge(funcs[i].bus, funcs[i].dev, funcs[i].fn) &&
            (int)(pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18) >> 8 & 0xFF) == bus)
            return (int)(pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18) >> 16 & 0xFF);
    return 255;
}

/* what the functions on bus sec need of a window: memory (in 1 MiB) and
   I/O (in 4 KiB); a bridge there counts as one of each, for its own */
static void bus_needs(int sec, uint64_t *mem, uint64_t *io)
{
    *mem = *io = 0;
    for (int dev = 0; dev < 32; dev++)
        for (int fn = 0; fn < 8; fn++) {
            uint32_t id = pci_cfg_read32((uint8_t)sec, (uint8_t)dev, (uint8_t)fn, 0);
            if ((id & 0xFFFF) == 0xFFFF) {
                if (fn == 0)
                    break;
                continue;
            }
            struct pci_dev d;
            fill(&d, sec, dev, fn, id);
            if (is_bridge(sec, dev, fn)) {
                *mem += 1u << 20;
                *io += 0x1000;
            } else
                for (int j = 0; j < 6; j++) {
                    uint32_t raw = pci_bar(&d, j);
                    uint64_t size = pci_bar_size(&d, j);
                    int io_bar = raw & 1;
                    /* (each its own size, aligned: the sum rounded up holds them, the biggest placed first) */
                    if (io_bar)
                        *io += size;
                    else
                        *mem += size;
                    j += !io_bar && (raw & 6) == 4;
                }
            if (fn == 0 && !(pci_cfg_read32((uint8_t)sec, (uint8_t)dev, 0, 0x0C) & 0x800000u))
                break;
        }
    uint64_t m = 1u << 20;
    while (m < *mem)
        m <<= 1;                        /* (a power of two: any mix of aligned BARs fits it) */
    *mem = m;
    if (*io)
        *io = (*io + 0xFFF) & ~0xFFFull;
}

/* a bridge hot-added (the firmware numbered and opened nothing): the next
   free bus number behind it (within its parent's), a memory window and
   an I/O one from its parent bus's space, decoding on; -1: no room */
static int bridge_setup(const struct pci_dev *d)
{
    int sec = d->bus + 1;               /* (the first number free in its parent's range) */
    while (sec <= bus_limit(d->bus) && sec <= 255 && bus_taken(sec, d->bus))
        sec++;
    if (sec > bus_limit(d->bus) || sec > 255) {
        kprintf("pci: %02x:%02x.%x: a bridge, but no bus number left behind its parent (up to %d)\n", d->bus,
                d->dev, d->fn, bus_limit(d->bus));
        return -1;
    }
    int sub = sec;                      /* (open as far as the free numbers go: a bridge behind it numbers
                                           in its range; bridge_close shrinks it to what was used) */
    while (sub < bus_limit(d->bus) && sub < 255 && !bus_taken(sub + 1, d->bus))
        sub++;
    uint32_t b = pci_read32(d, 0x18);
    pci_write32(d, 0x18, (b & 0xFF000000u) | (uint32_t)sub << 16 | (uint32_t)sec << 8 | d->bus);
    uint64_t mem, io, mem_size, io_size;
    bus_needs(sec, &mem_size, &io_size);
    if (place(d->bus, 0, 0, mem_size, 1u << 20, &mem) < 0) {
        kprintf("pci: %02x:%02x.%x: a bridge, but no room for its memory window\n", d->bus, d->dev, d->fn);
        pci_write32(d, 0x18, b & 0xFF000000u);
        return -1;
    }
    pci_write32(d, 0x20, (uint32_t)(mem >> 16 & 0xFFF0) | (uint32_t)((mem + mem_size - 1) >> 16 & 0xFFF0) << 16);
    pci_write32(d, 0x24, 0x0000FFF0u);  /* (prefetchable: closed; such BARs go in the memory window) */
    pci_write32(d, 0x28, 0);
    pci_write32(d, 0x2C, 0);
    int has_io = io_size && place(d->bus, 1, 0, io_size, 0x1000, &io) == 0;
    pci_write32(d, 0x30, 0);
    pci_write32(d, 0x1C, has_io ? (uint32_t)(io >> 8 & 0xF0) | (uint32_t)((io + io_size - 1) >> 8 & 0xF0) << 8
                                : 0x00F0u);
    pci_write32(d, 0x04, (pci_read32(d, 0x04) & 0xFFFF) | 0x07);   /* I/O, memory, forwarding (bus master) */
    win_next[sec][0] = win_next[sec][1] = 0;
    kprintf("pci: %02x:%02x.%x: a bridge, bus %02x behind it (memory %llu KiB at %#llx, %s)\n", d->bus, d->dev,
            d->fn, sec, (unsigned long long)mem_size >> 10, (unsigned long long)mem, has_io ? "I/O too" : "no I/O");
    return sec;
}

/* a hot-added bridge's subtree numbered: its subordinate down to the
   highest bus behind it (bridges behind it were closed first), leaving
   the rest to its siblings */
static void bridge_close(const struct pci_dev *d, int sec)
{
    uint32_t r = pci_read32(d, 0x18);
    int wide = (int)(r >> 16 & 0xFF), used = sec;
    EACH_FUNC(i)
        if (funcs[i].id != ANY && is_bridge(funcs[i].bus, funcs[i].dev, funcs[i].fn) &&
            funcs[i].bus >= sec && funcs[i].bus <= wide) {
            int sub = (int)(pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18) >> 16 & 0xFF);
            if (sub > used && sub <= wide)
                used = sub;
        }
    pci_write32(d, 0x18, (r & 0xFF00FFFFu) | (uint32_t)used << 16);
}

/* the functions in slot dev of bus that were not there: added, their
   places in out (at most max); how many */
int pci_slot_add(int bus, int dev, int *out, int max)
{
    int n = 0;
    if (!pci_present() || bus < 0 || bus > 255)
        return 0;
    scan();
    if (!bus_in_use(bus))
        win_next[bus][0] = win_next[bus][1] = 0;    /* (an empty bus: its windows from the bottom) */
    for (int fn = 0; fn < 8; fn++) {
        uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
        if ((id & 0xFFFF) == 0xFFFF) {
            if (fn == 0)
                break;
            continue;
        }
        int at = -1, known = 0;
        for (int i = 0; i < nfuncs; i++)
            if (funcs[i].bus == bus && funcs[i].dev == dev && funcs[i].fn == fn) {
                known = funcs[i].id != ANY;
                at = i;
            }
        if (!known && (at >= 0 || nfuncs < NFUNC) && n < max) {
            if (at < 0)
                at = nfuncs++;
            funcs[at].bus = (uint8_t)bus;
            funcs[at].dev = (uint8_t)dev;
            funcs[at].fn = (uint8_t)fn;
            funcs[at].id = ANY;         /* (its BARs: placed past the others') */
            struct pci_dev d;
            fill(&d, bus, dev, fn, id);
            assign_bars(&d);
            pci_line_set(&d);
            funcs[at].cls = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
            funcs[at].id = id;
            group_of[at] = -1;          /* (with an IOMMU: in no group, so not gated) */
            out[n++] = at;
            int sec = (pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x0C) >> 16 & 0x7F) == 1 &&
                              !(pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x18) >> 8 & 0xFF)
                          ? bridge_setup(&d) : -1;
            for (int k = 0; sec > 0 && k < 32 && n < max; k++)
                n += pci_slot_add(sec, k, out + n, max - n);   /* (what is behind it: added after it) */
            if (sec > 0)
                bridge_close(&d, sec);
        }
        if (fn == 0 && !(pci_cfg_read32((uint8_t)bus, (uint8_t)dev, 0, 0x0C) & 0x800000u))
            break;
    }
    return n;
}

/* the functions known in slot dev of bus: their places (at most max) */
int pci_slot_funcs(int bus, int dev, int *out, int max)
{
    int n = 0;
    EACH_FUNC(i)
        if (funcs[i].bus == bus && funcs[i].dev == dev && funcs[i].id != ANY && n < max)
            out[n++] = i;
    return n;
}

/* the function at place i gone (its slot ejected) */
void pci_gone(int i)
{
    if (i >= 0 && i < nfuncs) {
        funcs[i].id = ANY;
        funcs[i].cls = ANY;
        group_of[i] = -1;
    }
}

/* which driver took a device: the kernel's (pci_claim), or the gate's */
#define NCLAIM 64
static struct {
    uint8_t bus, dev, fn;
    const char *driver;
    void (*suspend)(void *);            /* suspend to RAM (pci_set_pm) */
    void (*resume)(void *);
    void *arg;
    int (*release)(void *);             /* it can let go (pci_set_release) */
    void *rarg;
} claims[NCLAIM];
static int nclaims;

void pci_set_pm(const struct pci_dev *d, void (*suspend)(void *), void (*resume)(void *), void *arg)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn) {
            claims[i].suspend = suspend;
            claims[i].resume = resume;
            claims[i].arg = arg;
        }
}

void pci_set_release(const struct pci_dev *d, int (*release)(void *), void *arg)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn) {
            claims[i].release = release;
            claims[i].rarg = arg;
        }
}

/* a kernel driver's device given up: its release, then no driver */
int pci_release(const struct pci_dev *d)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn && claims[i].driver) {
            if (strcmp(claims[i].driver, "vfio-pci") == 0 || !claims[i].release ||
                claims[i].release(claims[i].rarg) < 0)
                return -EBUSY;
            claims[i].driver = 0;
            claims[i].suspend = claims[i].resume = 0;
            claims[i].release = 0;
            return 0;
        }
    return 0;
}

#define NHOTDRV 8
static int (*hot_drivers[NHOTDRV])(const struct pci_dev *d);

void pci_hot_driver(int (*probe)(const struct pci_dev *d))
{
    for (int i = 0; i < NHOTDRV; i++)
        if (!hot_drivers[i]) {
            hot_drivers[i] = probe;
            return;
        }
}

/* a function that came after boot offered to the kernel's drivers, as at
   boot (Linux's: the bus's probe); one reserved for the gate is not */
void pci_hot_probe(const struct pci_dev *d)
{
    if (pci_driver(d))
        return;
    for (int i = 0; i < NHOTDRV && hot_drivers[i]; i++)
        if (hot_drivers[i](d) == 0)
            return;
}

/* before suspend to RAM: every kernel driver can put its device back
   (else -EBUSY, said which); then each quiet (its DMA and interrupts off) */
int pci_pm_suspend(void)
{
    return pci_pm_suspend_except(0);
}

/* the same, but the driver whose suspend argument is keep left going (the
   disk a hibernation image is written to) */
int pci_pm_suspend_except(void *keep)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].driver && !claims[i].resume && strcmp(claims[i].driver, "vfio-pci") != 0) {
            kprintf("rainyday: suspend: %02x:%02x.%x is %s's, which cannot resume it yet\n", claims[i].bus,
                    claims[i].dev, claims[i].fn, claims[i].driver);
            return -EBUSY;
        }
    for (int i = nclaims - 1; i >= 0; i--)
        if (claims[i].driver && claims[i].suspend && (!keep || claims[i].arg != keep))
            claims[i].suspend(claims[i].arg);
    return 0;
}

/* after the wake (the configuration space is back already): each driver
   sets its device up again, in the order they were found */
void pci_pm_resume(void)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].driver && claims[i].resume)
            claims[i].resume(claims[i].arg);
}

void pci_claim(const struct pci_dev *d, const char *driver)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn) {
            claims[i].driver = driver;
            return;
        }
    if (nclaims < NCLAIM) {
        claims[nclaims].bus = d->bus;
        claims[nclaims].dev = d->dev;
        claims[nclaims].fn = d->fn;
        claims[nclaims++].driver = driver;
    }
}

const char *pci_driver(const struct pci_dev *d)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn)
            return claims[i].driver;
    if (reserved(d->bus, d->dev, d->fn, (uint32_t)d->vendor | (uint32_t)d->device << 16))
        return "vfio-pci";
    return 0;
}

int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out)
{
    return pci_find_nth(vendor, device, 0, out);
}

static void fill(struct pci_dev *out, int bus, int dev, int fn, uint32_t id)
{
    out->bus = (uint8_t)bus;
    out->dev = (uint8_t)dev;
    out->fn = (uint8_t)fn;
    out->vendor = (uint16_t)id;
    out->device = (uint16_t)(id >> 16);
    out->irq = (uint8_t)(cfg(out, 0x3C) & 0xFF);
}

/* the nth (from 0) device of a class (0x010601: SATA, AHCI), in bus order */
int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    EACH_FUNC(i)
        if (funcs[i].cls == class_code && !reserved(funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id) &&
            nth-- == 0) {
            fill(out, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
            return 0;
        }
    return -1;
}

/* the nth (from 0) such device, in bus order */
int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    EACH_FUNC(i) {
        uint32_t id = funcs[i].id;
        if ((id & 0xFFFF) == vendor && (id >> 16) == device &&
            !reserved(funcs[i].bus, funcs[i].dev, funcs[i].fn, id) && nth-- == 0) {
            fill(out, funcs[i].bus, funcs[i].dev, funcs[i].fn, id);
            return 0;
        }
    }
    return -1;
}

/* power off or restart: no device may write to memory any more (a
   driver's, with the IOMMU off next, could write anywhere) */
void pci_dma_off_all(void)
{
    if (!pci_present())
        return;
    EACH_FUNC(i) {
        if (funcs[i].id == ANY)
            continue;
        struct pci_dev d;
        fill(&d, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
        uint32_t cmd = pci_read32(&d, 0x04);
        if (cmd & 0x04)
            pci_write32(&d, 0x04, (cmd & 0xFFFF) & ~0x04u);   /* (the status half: write 1 clears) */
    }
}

void pci_enable_mem_and_dma(const struct pci_dev *d)
{
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF0000u) | (cmd & 0xFFFF) | 0x06);   /* memory space, bus master */
}

int pci_cap(const struct pci_dev *d, uint8_t id)
{
    if (!(pci_read32(d, 0x04) >> 16 & 0x10))   /* (status: no capability list) */
        return 0;
    int off = pci_read32(d, 0x34) & 0xFC;
    for (int n = 0; off && n < 48; n++) {
        uint32_t v = pci_read32(d, (uint8_t)off);
        if ((v & 0xFF) == id)
            return off;
        off = (v >> 8) & 0xFC;
    }
    return 0;
}

/* its interrupt: a message (MSI, to the boot CPU) when it can send one, as
   that needs no routing tables; else its legacy line */
int pci_irq(const struct pci_dev *d, void (*fn)(void))
{
    int vec;
    return pci_irq_vec(d, fn, &vec);
}

void pci_irq_off(const struct pci_dev *d, int vec)
{
    int cap = pci_cap(d, 0x05);
    if (vec < 0 || !cap)
        return;
    pci_write32(d, (uint8_t)cap, pci_read32(d, (uint8_t)cap) & ~(1u << 16));   /* MSI enable off */
    msi_free(vec);
}

void pci_line_irq(const struct pci_dev *d, void (*fn)(void))
{
    uint32_t cmd = pci_read32(d, 0x04);
    if (cmd & (1u << 10))               /* its line turned off (by the firmware's driver): on */
        pci_write32(d, 0x04, (cmd & 0xFFFF) & ~(1u << 10));
    uint32_t gsi;
    uint8_t pin = (uint8_t)(cfg(d, 0x3C) >> 8);
    if (acpi_pci_gsi(d->bus, d->dev, pin, &gsi) == 0 && irq_register_pci(gsi, fn, 0, 0) == 0)
        return;                         /* (ACPI's routing: the line register means the PICs) */
    irq_register(d->irq, fn);
}

int pci_irq_vec(const struct pci_dev *d, void (*fn)(void), int *vecp)
{
    int cap = pci_cap(d, 0x05);
    int vec = cap ? msi_alloc(fn) : -1;
    *vecp = vec;
    if (vec < 0) {
        pci_line_irq(d, fn);
        return 0;
    }
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    int is64 = (ctl >> 16) & 0x80;
    uint64_t ma;
    uint32_t md;
    pci_msi_message(d, vec, &ma, &md);
    pci_write32(d, (uint8_t)(cap + 4), (uint32_t)ma);
    if (is64) {
        pci_write32(d, (uint8_t)(cap + 8), (uint32_t)(ma >> 32));
        pci_write32(d, (uint8_t)(cap + 12), md);
    } else {
        pci_write32(d, (uint8_t)(cap + 8), md);
    }
    /* enabled, one message (bits 6:4 = 0) */
    pci_write32(d, (uint8_t)cap, (ctl & ~(0x70u << 16)) | (1u << 16));
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) | (1u << 10));       /* its line: off */
    return 1;
}

/* MSI-X: entry 0 of its table, to this CPU; every source the device
   points at entry 0 then raises fn. 1: on; 0: it has no MSI-X (or no
   vector is left) and nothing changed. */
int pci_msix(const struct pci_dev *d, void (*fn)(void))
{
    int vec;
    return pci_msix_vec(d, fn, &vec);
}

/* MSI-X off and its vector (pci_msix_vec's) freed */
void pci_msix_off(const struct pci_dev *d, int vec)
{
    int cap = pci_cap(d, 0x11);
    if (cap)
        pci_write32(d, (uint8_t)cap, pci_read32(d, (uint8_t)cap) & ~(1u << 31));
    if (vec >= 0)
        msi_free(vec);
}

int pci_msix_vec(const struct pci_dev *d, void (*fn)(void), int *vecp)
{
    int cap = pci_cap(d, 0x11);
    *vecp = -1;
    if (!cap)
        return 0;
    uint32_t tbl = pci_read32(d, (uint8_t)(cap + 4));
    uint64_t base = pci_bar_addr(d, tbl & 7);
    if (!base)
        return 0;
    volatile uint8_t *entry = ioremap(base + (tbl & ~7u), 16);
    if (!entry)
        return 0;
    int vec = msi_alloc(fn);
    if (vec < 0)
        return 0;
    *vecp = vec;
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    pci_write32(d, (uint8_t)cap, ctl | (1u << 30));          /* enabled, all masked meanwhile */
    uint64_t ma;
    uint32_t md;
    pci_msi_message(d, vec, &ma, &md);
    writel((uint32_t)ma, entry);
    writel((uint32_t)(ma >> 32), entry + 4);
    writel(md, entry + 8);
    writel(0, entry + 12);                                  /* unmasked */
    pci_write32(d, (uint8_t)cap, (ctl | (1u << 31)) & ~(1u << 30));
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) | (1u << 10));       /* its line: off */
    return 1;
}

/* a memory BAR's address, 64-bit ones whole; 0 for I/O space or none */
uint64_t pci_bar_addr(const struct pci_dev *d, int n)
{
    uint32_t bar = pci_bar(d, n);
    if (bar & 1)
        return 0;
    uint64_t a = bar & ~0xFu;
    if ((bar & 6) == 4 && n < 5)
        a |= (uint64_t)pci_bar(d, n + 1) << 32;
#ifdef ARCH_PCI_OFFSET
    if (a && a < 1ULL << 32)
        a += pci_mem_offset;            /* (what the CPU sees) */
#endif
    return a;
}

void pci_enable_io_and_dma(const struct pci_dev *d)
{
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF0000u) | (cmd & 0xFFFF) | 0x05);   /* I/O space, bus master */
}

uint32_t pci_bar(const struct pci_dev *d, int n)
{
    return pci_read32(d, (uint8_t)(0x10 + 4 * n));
}

/* a BAR's size (its address bits that hold a written 1 stay 0), with its
   decoding off meanwhile; 0: none. 64-bit BARs whole. */
uint64_t pci_bar_size(const struct pci_dev *d, int n)
{
    uint8_t off = (uint8_t)(0x10 + 4 * n);
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) & ~3u);
    uint32_t old = pci_read32(d, off);
    pci_write32(d, off, 0xFFFFFFFFu);
    uint32_t lo = pci_read32(d, off);
    pci_write32(d, off, old);
    uint64_t size = 0;
    if (old & 1) {                      /* I/O space: 16 address bits */
        if (lo & ~3u)
            size = (~(uint64_t)(lo & ~3u) + 1) & 0xFFFF;
    } else if ((old & 6) == 4 && n < 5) {   /* 64-bit memory */
        uint8_t hi_off = (uint8_t)(off + 4);
        uint32_t oldhi = pci_read32(d, hi_off);
        pci_write32(d, hi_off, 0xFFFFFFFFu);
        uint64_t mask = (uint64_t)pci_read32(d, hi_off) << 32 | (lo & ~0xFu);
        pci_write32(d, hi_off, oldhi);
        if (mask)
            size = ~mask + 1;
    } else if (lo & ~0xFu) {            /* 32-bit memory */
        size = (~(uint64_t)(lo & ~0xFu) + 1) & 0xFFFFFFFFu;
    }
    pci_write32(d, 0x04, cmd & 0xFFFF);
    return size;
}

/* function-level reset, if its PCI Express capability offers one; the
   caller waits 100 ms before touching it again. 0: started. */
int pci_flr(const struct pci_dev *d)
{
    int cap = pci_cap(d, 0x10);
    if (!cap || !(pci_read32(d, (uint8_t)(cap + 4)) & (1u << 28)))
        return -1;
    uint32_t ctl = pci_read32(d, (uint8_t)(cap + 8));
    pci_write32(d, (uint8_t)(cap + 8), (ctl & 0xFFFF) | (1u << 15));
    return 0;
}

/* ---- isolation groups (ticket 0036) ----

   The smallest sets of functions the IOMMU can tell apart, made by
   Linux's rules (drivers/iommu/iommu.c, pci_device_group), so that
   /sys/kernel/iommu_groups reads the same as there:
   - aliases: a PCIe-to-PCI bridge sends what comes from behind it with
     its secondary bus and devfn 0 as requester id, a conventional PCI
     bridge with its own: everything behind one is in the bridge's group;
   - peer to peer: going up from there, every bridge whose path to the
     root has no ACS (Access Control Services: requests redirected up to
     the IOMMU, sources checked) lets the devices below it reach each
     other: they are all in that bridge's group;
   - functions of one multifunction device without ACS reach each other:
     one group.
   ACS is turned on first where a function has it (Linux does so when an
   IOMMU asks); reading it needs the extended space (ECAM): without that
   nothing has ACS, which only makes groups bigger. Linux's per-device
   quirks (ACS some chipsets have without saying, DMA aliases of some
   controllers) are not here. Numbered in bus order, as Linux adds them
   (firmware numbers buses depth first). */
#define ACS_SV 0x01
#define ACS_RR 0x04
#define ACS_CR 0x08
#define ACS_UF 0x10
#define ACS_WANT (ACS_SV | ACS_RR | ACS_CR | ACS_UF)

static int16_t bridge_to[256];          /* the function whose secondary bus it is; -1: a root bus */

static uint32_t fcfg(int i, uint16_t off)
{
    return pci_cfg_read_ext(funcs[i].bus, funcs[i].dev, funcs[i].fn, off);
}

/* its PCI Express port type; -1: not PCI Express */
static int pcie_type(int i)
{
    struct pci_dev d;
    fill(&d, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
    int cap = pci_cap(&d, 0x10);
    return cap ? (int)(pci_read32(&d, (uint8_t)cap) >> 20 & 0xF) : -1;
}
#define T_ROOT_PORT 4
#define T_UPSTREAM 5
#define T_DOWNSTREAM 6
#define T_PCI_BRIDGE 7                  /* PCIe to PCI */
#define T_PCIE_BRIDGE 8                 /* PCI to PCIe */
#define T_RC_EC 10

static int multifunction(int i)
{
    return funcs[i].fn || (pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x0C) & 0x800000u);
}

/* its ACS capability's offset in the extended space; 0: none */
static int acs_cap(int i)
{
    if (pcie_type(i) < 0)
        return 0;
    uint16_t off = 0x100;
    for (int n = 0; off >= 0x100 && n < 480; n++) {
        uint32_t v = fcfg(i, off);
        if (v == 0 || v == 0xFFFFFFFFu)
            return 0;
        if ((v & 0xFFFF) == 0x000D)
            return off;
        off = (uint16_t)(v >> 20 & 0xFFC);
    }
    return 0;
}

/* Linux's pci_acs_flags_enabled: what it can do of SV, RR, CR, UF, on */
static int acs_on(int i)
{
    int at = acs_cap(i);
    if (!at)
        return 0;
    uint32_t v = fcfg(i, (uint16_t)(at + 4));
    uint32_t want = ACS_WANT & (v & 0xFFFF);
    return ((v >> 16) & want) == want;
}

/* Linux's pci_acs_enabled: may it reach a peer without the IOMMU seeing? (0: yes) */
static int acs_ok(int i)
{
    switch (pcie_type(i)) {
    case -1:                            /* conventional PCI: a shared bus */
    case T_PCIE_BRIDGE:
    case T_PCI_BRIDGE:
    case T_RC_EC:
        return 0;
    case T_ROOT_PORT:
    case T_DOWNSTREAM:
        return acs_on(i);
    case 0: case 1: case T_UPSTREAM: case 9:   /* endpoints, an upstream port */
        return multifunction(i) ? acs_on(i) : 1;
    }
    return 1;
}

static int parent(int i)
{
    return bridge_to[funcs[i].bus];
}

/* ACS from i up to the root, all the way (pci_acs_path_enabled) */
static int acs_path(int i)
{
    for (int n = 0; i >= 0 && n < 256; n++, i = parent(i))
        if (!acs_ok(i))
            return 0;
    return 1;
}

static int group_new(int i)
{
    /* aliases: the bridges that put their own requester id on its DMA */
    int top = i, p = i;
    for (int n = 0; (p = parent(p)) >= 0 && n < 256; n++) {
        int t = pcie_type(p);
        if (t == T_ROOT_PORT || t == T_UPSTREAM || t == T_DOWNSTREAM)
            continue;
        if (t != -1 && t != T_PCI_BRIDGE && t != T_PCIE_BRIDGE)
            continue;
        top = p;
        if (group_of[p] >= 0)
            return group_of[p];
    }
    /* up to where ACS keeps it from its peers */
    p = top;
    for (int n = 0; (p = parent(p)) >= 0 && n < 256; n++) {
        if (acs_path(p))
            break;
        top = p;
        if (group_of[top] >= 0)
            return group_of[top];
    }
    /* the other functions of its device, when neither isolates itself */
    if (multifunction(top) && !acs_ok(top))
        for (int k = 0; k < nfuncs; k++)
            if (k != top && funcs[k].bus == funcs[top].bus && funcs[k].dev == funcs[top].dev &&
                group_of[k] >= 0 && !acs_ok(k))
                return group_of[k];
    return ngroups++;
}

void pci_groups_init(void)
{
    if (!pci_present())
        return;
    scan();
    for (int b = 0; b < 256; b++)
        bridge_to[b] = -1;
    EACH_FUNC(i) {
        uint32_t hdr = pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x0C) >> 16 & 0x7F;
        if (hdr == 1 || hdr == 2) {
            int sec = (int)(pci_cfg_read32(funcs[i].bus, funcs[i].dev, funcs[i].fn, 0x18) >> 8 & 0xFF);
            if (sec > funcs[i].bus && bridge_to[sec] < 0)   /* (a bus below its bridge's, once) */
                bridge_to[sec] = (int16_t)i;
        }
        int at = acs_cap(i);            /* ACS on where it is offered (pci_std_enable_acs) */
        if (at) {
            uint32_t v = fcfg(i, (uint16_t)(at + 4));
            pci_cfg_write_ext(funcs[i].bus, funcs[i].dev, funcs[i].fn, (uint16_t)(at + 4),
                              (v & 0xFFFF) | ((v >> 16) | (v & ACS_WANT)) << 16);
        }
    }
    ngroups = 0;
    EACH_FUNC(i)
        group_of[i] = -1;
    EACH_FUNC(i)
        group_of[i] = (int16_t)group_new(i);
}

int pci_group(const struct pci_dev *d)
{
    if (ngroups < 0)
        return -1;
    EACH_FUNC(i)
        if (funcs[i].bus == d->bus && funcs[i].dev == d->dev && funcs[i].fn == d->fn)
            return group_of[i];
    return -1;
}

int pci_group_size(int group)
{
    int n = 0;
    if (ngroups >= 0)
        EACH_FUNC(i)
            n += group_of[i] == group;
    return n;
}

/* ---- S3: every function's configuration space kept and put back ----
   The machine's reset clears what the firmware and the drivers set (the
   BARs, bridges' bus numbers and windows, the command register, MSI, a
   PCIe port's slot control); after it the header goes back from the top
   down with the command register last (Linux's order), then MSI's message,
   MSI-X's table (in a BAR's memory, so kept apart) and its control, and
   the PCI Express control registers. */
#define MSIX_KEPT 64
static struct saved_cfg { uint32_t cfg[64]; uint32_t (*msix)[4]; int nmsix; } *saved_cfg;

void pci_suspend_all(void)
{
    if (!pci_present())
        return;
    if (!saved_cfg && !(saved_cfg = kmalloc(sizeof *saved_cfg * NFUNC)))
        return;
    EACH_FUNC(i) {
        struct saved_cfg *c = &saved_cfg[i];
        c->nmsix = 0;
        if (funcs[i].id == ANY)
            continue;
        struct pci_dev d;
        fill(&d, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
        for (int k = 0; k < 64; k++)
            c->cfg[k] = pci_read32(&d, (uint8_t)(4 * k));
        int cap = pci_cap(&d, 0x11);
        if (cap && (c->cfg[cap / 4] >> 31)) {            /* MSI-X on: its table */
            uint32_t tbl = c->cfg[cap / 4 + 1];
            uint64_t base = pci_bar_addr(&d, tbl & 7);
            int n = (int)(c->cfg[cap / 4] >> 16 & 0x7FF) + 1;
            if (n > MSIX_KEPT)
                n = MSIX_KEPT;
            volatile uint32_t *t = base ? ioremap(base + (tbl & ~7u), (uint64_t)n * 16) : 0;
            if (t && (c->msix || (c->msix = kmalloc(sizeof *c->msix * MSIX_KEPT)))) {
                for (int e = 0; e < n; e++)
                    for (int w = 0; w < 4; w++)
                        c->msix[e][w] = t[4 * e + w];
                c->nmsix = n;
            }
        }
    }
}

/* function i's configuration as kept at suspend, put back (if it is still there) */
static void resume_one(int i)
{
    struct saved_cfg *c = &saved_cfg[i];
    if (funcs[i].id == ANY)
        return;
    struct pci_dev d;
    fill(&d, funcs[i].bus, funcs[i].dev, funcs[i].fn, funcs[i].id);
    if (pci_read32(&d, 0) != c->cfg[0])
        return;                         /* (not there now: its slot emptied while asleep) */
    uint32_t cls = c->cfg[2] >> 16;
    if (cls == 0x0600 || cls == 0x0601)
        for (int k = 16; k < 64; k++)       /* the chipset's own (q35's LPC: the ACPI registers' base, its
                                               enable; the MCH's): the firmware does not set them on wake */
            if (pci_read32(&d, (uint8_t)(4 * k)) != c->cfg[k])
                pci_write32(&d, (uint8_t)(4 * k), c->cfg[k]);
    for (int k = 15; k >= 4; k--)
        pci_write32(&d, (uint8_t)(4 * k), c->cfg[k]);
    pci_write32(&d, 0x0C, c->cfg[3] & 0xFFFFu);  /* (cache line, latency: not BIST, which a write starts) */
    pci_write32(&d, 0x04, c->cfg[1] & 0xFFFF);
    int cap = pci_cap(&d, 0x05);
    if (cap) {
        uint32_t ctl = c->cfg[cap / 4];
        int is64 = (ctl >> 16) & 0x80;
        pci_write32(&d, (uint8_t)(cap + 4), c->cfg[cap / 4 + 1]);
        pci_write32(&d, (uint8_t)(cap + 8), c->cfg[cap / 4 + 2]);
        if (is64)
            pci_write32(&d, (uint8_t)(cap + 12), c->cfg[cap / 4 + 3]);
        pci_write32(&d, (uint8_t)cap, ctl);
    }
    if ((cap = pci_cap(&d, 0x11))) {
        uint32_t ctl = c->cfg[cap / 4];
        if (c->nmsix) {
            uint32_t tbl = c->cfg[cap / 4 + 1];
            pci_write32(&d, (uint8_t)cap, (ctl | 1u << 30) & 0xFFFF0000u);   /* (masked meanwhile) */
            uint64_t base = pci_bar_addr(&d, tbl & 7);
            volatile uint32_t *t = base ? ioremap(base + (tbl & ~7u), (uint64_t)c->nmsix * 16) : 0;
            for (int e = 0; t && e < c->nmsix; e++)
                for (int w = 0; w < 4; w++)
                    t[4 * e + w] = c->msix[e][w];
        }
        pci_write32(&d, (uint8_t)cap, ctl & 0xFFFF0000u);
    }
    if ((cap = pci_cap(&d, 0x10))) {
        static const uint8_t regs[] = { 0x08, 0x10, 0x18, 0x28, 0x30 };   /* device, link, slot control; 2s */
        for (unsigned r = 0; r < sizeof regs; r++)
            if (cap + regs[r] < 256)
                pci_write32(&d, (uint8_t)(cap + regs[r]), c->cfg[(cap + regs[r]) / 4] & 0xFFFFu);
    }
}

void pci_resume_all(void)
{
    if (!saved_cfg)
        return;
    EACH_FUNC(i)
        resume_one(i);
}

/* one function's, again: a gated device reset after a hibernation (vfio.c) */
void pci_resume_dev(const struct pci_dev *d)
{
    if (!saved_cfg)
        return;
    EACH_FUNC(i)
        if (funcs[i].bus == d->bus && funcs[i].dev == d->dev && funcs[i].fn == d->fn)
            resume_one(i);
}
