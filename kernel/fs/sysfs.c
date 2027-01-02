/* Rainyday: sysfs, /sys. The devices there are, as Linux lays them out:
   each under /sys/devices/virtual/<class>/<name> with its "dev" and
   "uevent" (what mdev -s reads to make /dev), and links to it from
   /sys/class/<class>, /sys/block and /sys/dev/{block,char}/MAJ:MIN; the
   network interfaces with their address, MTU, state and counters; the
   disk's size; the one CPU; the screen (graphics/fb0, under the platform
   device simple-framebuffer.0 as Linux's firmware framebuffer: Xorg's
   fbdev driver looks for fb0/device); the PCI functions (/sys/bus/pci/devices, what
   lspci reads: ids, class, and the driver that took each), and with an
   IOMMU their isolation groups (/sys/kernel/iommu_groups/N/devices, and
   each function's iommu_group link). Read-only,
   but for giving a PCI device no driver took to the gate after boot, as
   Linux binds vfio-pci: its driver_override, then bus/pci/drivers_probe
   or bus/pci/drivers/vfio-pci/bind. Values that change are made when
   read. */
#include "../mm/swap.h"
#include "../pstore.h"
#include "config.h"
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../mm.h"
#include "../cred.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../power.h"
#include "../dev/rtc.h"
#include <rainyday/drihost.h>
#include "../lib/string.h"
#include "../errno.h"
#include "../tty.h"
#include "../console.h"
#include "../dev/blk.h"
#include "../dev/pci.h"
#include "../dev/vfio.h"
#include "../dev/usbfs.h"
#include "asm/setup.h"
#include "../dev/fb.h"
#include "../dev/input.h"
#include "../multiboot.h"
#include "../net/net.h"
#include "../ns.h"
#include "../net/socket.h"
#include "asm/rtc.h"
#include "../acpi/power.h"
#include "asm/smp.h"

/* the arch's word on a speculative-execution flaw (Linux's
   /sys/devices/system/cpu/vulnerabilities text), or 0: no file */
__attribute__((weak)) const char *cpu_vulnerability(const char *name)
{
    (void)name;
    return 0;
}

/* a kernel uevent out: to netlink (udevd, mdev -d) and, when
   kernel.hotplug names one, to its helper (proc.c; 0190) */
static void uevent_out(const char *b, size_t len)
{
    nl_broadcast(NETLINK_KOBJECT_UEVENT, 1, b, len, 0, 0, 0, 0);
    hotplug_event(b, len);
}

/* fixed text: the file's own, in its fsdata, which goes with it */
static long gen_text(struct inode *ip, char *buf, size_t n)
{
    const char *t = ip->fsdata ? ip->fsdata : "";
    size_t k = strlen(t);
    if (k > n)
        k = n;
    memcpy(buf, t, k);
    return (long)k;
}

static struct inode *sysroot;

static void mkdirs(const char *path)
{
    char p[160];
    size_t len = strlen(path);
    if (len >= sizeof p)
        return;
    memcpy(p, path, len + 1);
    for (size_t i = 1; i <= len; i++)
        if (p[i] == '/' || p[i] == 0) {
            char c = p[i];
            p[i] = 0;
            struct inode *ip;
            if (fs_lookup(fs_ipath(sysroot), p, &ip) < 0)
                fs_create(fs_ipath(sysroot), p, S_IFDIR | 0755, &ip);
            p[i] = c;
        }
}

static long uevent_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);

static struct inode *gen_file(const char *path, long (*gen)(struct inode *, char *, size_t), int arg)
{
    struct inode *ip = 0;
    if (fs_create(fs_ipath(sysroot), path, S_IFREG | 0444, &ip) < 0 && !ip)
        return 0;                       /* (no memory: the file is not there) */
    ip->gen = gen;
    ip->arg = arg;
    size_t len = strlen(path);
    if (len > 7 && strcmp(path + len - 7, "/uevent") == 0 && !ip->priv) {
        /* a device's uevent: written, it sends the device's event again
           (udevadm trigger's coldplug). priv: the device's directory; it
           goes with the file (fsdata: once a partition was scanned and
           dropped, its path stayed) */
        char *dir = kstrdup(path);
        if (dir) {
            dir[len - 7] = 0;
            ip->priv = ip->fsdata = dir;
            ip->rw = uevent_rw;
            ip->mode = S_IFREG | 0644;
        }
    }
    return ip;
}

static void text(const char *path, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void text(const char *path, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int len = kvsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (len >= (int)sizeof tmp)
        len = sizeof tmp - 1;
    char *t = kmalloc((size_t)len + 1);
    if (!t)
        return;
    memcpy(t, tmp, (size_t)len + 1);
    struct inode *ip = gen_file(path, gen_text, 0);
    if (!ip) {
        kfree(t);
        return;
    }
    if (ip->fsdata != ip->priv)         /* (made again: the text before; a uevent's directory stays) */
        kfree(ip->fsdata);
    ip->fsdata = t;
}

static void mklink(const char *path, const char *target)
{
    fs_symlink(fs_ipath(sysroot), path, target);
}

/* a class device's "subsystem" link (dir: devices/.../NAME) to class/CLASS:
   what sd-device takes the subsystem from (udevadm trigger enumerates
   only devices that have one) */
static void subsystem_link(const char *dir, const char *class)
{
    char p[192], t[192];
    int up = 1, k = 0;
    for (const char *q = dir; *q; q++)
        up += *q == '/';
    for (int i = 0; i < up && k < (int)sizeof t - 4; i++)
        k += ksnprintf(t + k, sizeof t - (size_t)k, "../");
    ksnprintf(t + k, sizeof t - (size_t)k, "class/%s", class);
    ksnprintf(p, sizeof p, "%s/subsystem", dir);
    mklink(p, t);
}

/* a device: PARENT/CLASS/NAME (parent: devices/virtual, or the platform
   device it belongs to), with dev and uevent, and its links */
static void device_in(const char *parent, const char *class, const char *name, int block,
                      uint32_t rdev, const char *devtype)
{
    char d[128], p[160], t[160];
    ksnprintf(d, sizeof d, "%s/%s/%s", parent, class, name);
    mkdirs(d);
    ksnprintf(p, sizeof p, "%s/dev", d);
    text(p, "%u:%u\n", rdev >> 8, rdev & 0xFF);
    ksnprintf(p, sizeof p, "%s/uevent", d);
    text(p, "MAJOR=%u\nMINOR=%u\nDEVNAME=%s\n%s%s%s", rdev >> 8, rdev & 0xFF, name,
         devtype ? "DEVTYPE=" : "", devtype ? devtype : "", devtype ? "\n" : "");
    ksnprintf(p, sizeof p, "class/%s", class);
    mkdirs(p);
    subsystem_link(d, class);
    ksnprintf(p, sizeof p, "class/%s/%s", class, name);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/%s/%u:%u", block ? "block" : "char", rdev >> 8, rdev & 0xFF);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
    if (block) {
        ksnprintf(p, sizeof p, "block/%s", name);
        ksnprintf(t, sizeof t, "../%s", d);
        mklink(p, t);
    }
}

static void device(const char *class, const char *name, int block, uint32_t rdev,
                   const char *devtype)
{
    device_in("devices/virtual", class, name, block, rdev, devtype);
}

/* a platform device, as Linux makes for the firmware's framebuffer:
   devices/platform/NAME.0 with uevent and modalias, subsystem ->
   bus/platform (listed there) and driver -> its driver there */
static void platform_device(const char *name)
{
    char d[96], p[160], t[160];
    ksnprintf(d, sizeof d, "devices/platform/%s.0", name);
    mkdirs(d);
    ksnprintf(p, sizeof p, "%s/uevent", d);
    text(p, "DRIVER=%s\nMODALIAS=platform:%s\n", name, name);
    ksnprintf(p, sizeof p, "%s/modalias", d);
    text(p, "platform:%s\n", name);
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    mklink(p, "../../../bus/platform");
    ksnprintf(p, sizeof p, "bus/platform/drivers/%s", name);
    mkdirs(p);
    ksnprintf(p, sizeof p, "%s/driver", d);
    ksnprintf(t, sizeof t, "../../../bus/platform/drivers/%s", name);
    mklink(p, t);
    mkdirs("bus/platform/devices");
    ksnprintf(p, sizeof p, "bus/platform/devices/%s.0", name);
    ksnprintf(t, sizeof t, "../../../%s", d);
    mklink(p, t);
    ksnprintf(p, sizeof p, "bus/platform/drivers/%s/%s.0", name, name);
    ksnprintf(t, sizeof t, "../../../../%s", d);
    mklink(p, t);
}

/* ---- values made when read ---- */

/* an interface's files: arg = ifindex * 32 + which (lo is ifindex 1) */
enum { NA_ADDRESS, NA_BROADCAST, NA_MTU, NA_IFINDEX, NA_IFLINK, NA_TYPE, NA_ADDR_LEN, NA_TXQLEN,
       NA_UEVENT, NA_OPERSTATE, NA_CARRIER, NA_FLAGS,
       NA_RX_BYTES, NA_TX_BYTES, NA_RX_PACKETS, NA_TX_PACKETS, NA_RX_DROPPED, NA_TX_DROPPED,
       NA_ADDR_ASSIGN, NA_NAME_ASSIGN, NA_DEV_ID, NA_DEV_PORT,
       NA_TUN /* a TUN or TAP alone: tun_flags, owner, group */, NA_FILES = NA_TUN + 3 };
static const char *const net_files[NA_FILES] = {
    "address", "broadcast", "mtu", "ifindex", "iflink", "type", "addr_len", "tx_queue_len",
    "uevent", "operstate", "carrier", "flags",
    "statistics/rx_bytes", "statistics/tx_bytes", "statistics/rx_packets", "statistics/tx_packets",
    "statistics/rx_dropped", "statistics/tx_dropped",
    "addr_assign_type", "name_assign_type", "dev_id", "dev_port",
    "tun_flags", "owner", "group",
};
#define LO_INDEX 1

static long put(char *buf, size_t n, const char *fmt, uint64_t v)
{
    int k = ksnprintf(buf, n, fmt, v);
    return k < (int)n ? k : (long)n;
}

static long text_at(const char *t, uint64_t off, void *buf, uint64_t n);

/* a bridge's setting: its number, read or written (arg: index * 32 + which) */
static long br_attr_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    uint64_t *v = br_attr((int)(ip->arg / 32), (int)(ip->arg % 32));
    if (!v)
        return -ENODEV;
    if (!write) {
        char t[24];
        ksnprintf(t, sizeof t, "%lu\n", (unsigned long)*v);
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_NET_ADMIN))
        return -EPERM;
    const char *in = buf;
    uint64_t x = 0, k = 0;
    while (k < n && in[k] >= '0' && in[k] <= '9' && x < (1ull << 40))
        x = x * 10 + (uint64_t)(in[k++] - '0');
    if (k == 0 || (k < n && in[k] != '\n' && in[k] != ' '))
        return -EINVAL;
    int e = br_attr_ok((int)(ip->arg % 32), x);
    if (e < 0)
        return e;
    *v = x;
    return (long)n;
}

static long gen_net(struct inode *ip, char *buf, size_t n)
{
    int index = (int)(ip->arg / 32), which = (int)(ip->arg % 32), k;
    int lo = index == LO_INDEX;
    struct netdev *d = lo ? 0 : netdev_any(index);      /* (/sys has the first namespace's) */
    if (!lo && !d)
        return 0;                       /* (gone) */
    static const uint8_t zero[6];
    const uint8_t *m = lo || d->l3 ? zero : d->mac;
    int up = lo ? netif.lo_up : d->up;
    int carrier = lo || !d->nocarrier;
    switch (which) {
    case NA_ADDRESS:
        k = ksnprintf(buf, n, "%02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
        break;
    case NA_BROADCAST:
        k = ksnprintf(buf, n, "%s\n", lo || d->l3 ? "00:00:00:00:00:00" : "ff:ff:ff:ff:ff:ff");
        break;
    case NA_MTU:      return put(buf, n, "%llu\n", lo ? 65536 : NETDEV_MTU(d));
    case NA_IFINDEX:  return put(buf, n, "%llu\n", (uint64_t)index);
    case NA_IFLINK:   return put(buf, n, "%llu\n", (uint64_t)(lo ? index : d->veth ? ((struct netdev *)d->priv)->index : d->lower ? d->lower : index));
    case NA_TYPE:     return put(buf, n, "%llu\n", lo ? 772 : d->l3 ? 65534 : 1);
    case NA_ADDR_LEN: return put(buf, n, "%llu\n", lo || !d->l3 ? 6 : 0);
    case NA_TXQLEN:   return put(buf, n, "%llu\n", 1000);
    /* what udev's net_id reads to name a card by where it is (enp0s2; 99-default.link):
       a card's MAC is its own (NET_ADDR_PERM 0), the others' made up (NET_ADDR_RANDOM 1);
       a card's name the kernel's eth%d (NET_NAME_ENUM 1: udev may rename it), lo's
       predictable (2), the rest a user's (NET_NAME_USER 3: kept). One port a card */
    case NA_ADDR_ASSIGN: return put(buf, n, "%llu\n", lo || d->slot[0] ? 0 : 1);
    case NA_NAME_ASSIGN: return put(buf, n, "%llu\n", lo ? 2 : d->slot[0] ? 1 : 3);
    case NA_DEV_ID:      return put(buf, n, "0x%llx\n", 0);
    case NA_DEV_PORT:    return put(buf, n, "%llu\n", 0);
    case NA_UEVENT:
        k = ksnprintf(buf, n, "INTERFACE=%s\nIFINDEX=%d\n", lo ? "lo" : d->name, index);
        break;
    case NA_OPERSTATE:
        k = lo ? up ? 0 : 2 : netdev_operstate(d);
        k = ksnprintf(buf, n, "%s", k == 0 ? "unknown\n" : k == 6 ? "up\n" : k == 3 ? "lowerlayerdown\n" : "down\n");
        break;
    case NA_CARRIER:                    /* (as Linux: not while it is down) */
        return up ? put(buf, n, "%llu\n", (uint64_t)carrier) : -EINVAL;
    case NA_FLAGS:
        return put(buf, n, "0x%llx\n", (lo ? 0x8 : d->l3 ? 0x1090 : 0x1002) | (uint64_t)(up ? 1 : 0));
    case NA_TUN: case NA_TUN + 1: case NA_TUN + 2:
        if (lo || !tun_is(d))
            return 0;
        k = ksnprintf(buf, n, which == NA_TUN ? "0x%llx\n" : "%lld\n", tun_attr(d, which - NA_TUN));
        break;
    default: {
        uint64_t v = 0;
        if (d) {
            uint64_t all[6] = { d->rx_bytes, d->tx_bytes, d->rx_packets, d->tx_packets,
                                d->rx_dropped, d->tx_dropped };
            v = all[which - NA_RX_BYTES];
        } else if (which < NA_RX_BYTES + 4) {   /* lo: out is in */
            v = which < NA_RX_BYTES + 2 ? netif.lo_bytes : netif.lo_packets;
        }
        return put(buf, n, "%llu\n", v);
    }
    }
    return k < (int)n ? k : (long)n;
}

/* a block device's size in sectors, whether it is read-only (arg: its
   number) */
static long gen_disk_size(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg);
    return put(buf, n, "%llu\n", d ? d->sectors : 0);
}

static long gen_disk_ro(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg);
    return put(buf, n, "%llu\n", (uint64_t)(d && d->readonly));
}

/* a loop device's file (reading it unbound: ENOENT, as Linux has none) */
static long gen_loop_file(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg);
    const char *name = d ? loop_backing(d) : 0;
    if (!name)
        return -ENOENT;
    int k = ksnprintf(buf, n, "%s\n", name);
    return k < (int)n ? k : (long)n;
}

/* a block device's directory: devices/virtual/block/NAME, a partition's
   under its disk's (as Linux's: sd-device finds a disk's partitions
   there). Its files are made when read, from the device: a partition can
   come and go after boot (BLKRRPART, BLKPG, a loop's partition scan) */
enum { BK_DEV, BK_UEVENT, BK_PARTITION, BK_START, BK_PARTSCAN, BK_EXT_RANGE, BK_LBSIZE, BK_LOOP };       /* (BK_LOOP + 0 .. 3) */
#define BK_DISCMAX (BK_LOOP + 4)        /* queue/discard_max_bytes (and _hw_): 0, none */
#define BK_DISCGRAN (BK_LOOP + 5)       /* queue/discard_granularity */
static uint64_t uevent_seq;
static void uev_add(char *b, size_t size, int *k, const char *fmt, const char *s, unsigned long long n);

static long gen_blk(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg & 0xFFFFFu);
    if (!d)
        return 0;
    int k;
    switch (ip->arg >> 24) {
    case BK_DEV: k = ksnprintf(buf, n, "%u:%u\n", DEV_MAJOR(d->rdev), DEV_MINOR(d->rdev)); break;
    case BK_PARTITION: k = ksnprintf(buf, n, "%d\n", d->partno); break;
    case BK_START: k = ksnprintf(buf, n, "%llu\n", (unsigned long long)d->start); break;
    case BK_PARTSCAN: k = ksnprintf(buf, n, "%d\n", !d->noparts); break;     /* (Linux 6.10's, and loop/partscan) */
    case BK_LBSIZE: k = ksnprintf(buf, n, "%u\n", blk_lbsize(d)); break;
    case BK_DISCMAX: {
        struct blkdev *w = d->disk;     /* (0 for "any": a byte count that cannot be passed) */
        uint64_t m = !w->discard ? 0 : w->discard_max ? w->discard_max * 512 : 0xFFFFFFFFull * 512;
        k = ksnprintf(buf, n, "%llu\n", (unsigned long long)m);
        break;
    }
    case BK_DISCGRAN: {
        struct blkdev *w = d->disk;
        k = ksnprintf(buf, n, "%u\n", !w->discard ? 0 : (w->discard_gran ? w->discard_gran : 1) * blk_lbsize(d));
        break;
    }
    case BK_LOOP: case BK_LOOP + 1: case BK_LOOP + 2: case BK_LOOP + 3: {
        uint64_t v;
        if (loop_value(d, (int)(ip->arg >> 24) - BK_LOOP, &v) < 0)
            return -ENOENT;             /* (unbound: as backing_file) */
        k = ksnprintf(buf, n, "%llu\n", (unsigned long long)v);
        break;
    }
    case BK_EXT_RANGE: k = ksnprintf(buf, n, "%d\n", d->noparts ? 1 : VD_MINORS); break;
    default:
        k = ksnprintf(buf, n, "MAJOR=%u\nMINOR=%u\nDEVNAME=%s\nDEVTYPE=%s\n", DEV_MAJOR(d->rdev),
                      DEV_MINOR(d->rdev), d->name, d->partno ? "partition" : "disk");
        if (d->partno && k < (int)n)
            k += ksnprintf(buf + k, n - (size_t)k, "PARTN=%d\n", d->partno);
    }
    return k < (int)n ? k : (long)n;
}

static void rw_file(const char *path, int mode, long (*rw)(struct inode *, uint64_t, void *, uint64_t, int),
                    int arg);
static long zram_file(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg & 0xFFFFFu);
    return d ? zram_attr(d, (int)((uint32_t)ip->arg >> 24), off, buf, n, write) : -ENODEV;
}

static long zswap_file(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    return zswap_param((int)ip->arg, off, buf, n, write);
}

static void block_dir(struct blkdev *d, char *dir, size_t n)
{
    if (d->partno)
        ksnprintf(dir, n, "devices/virtual/block/%s/%s", d->disk->name, d->name);
    else
        ksnprintf(dir, n, "devices/virtual/block/%s", d->name);
}

static void block_device(struct blkdev *d)
{
    char dir[96], p[160], t[160];
    uint32_t a = d->rdev & 0xFFFFFu;
    block_dir(d, dir, sizeof dir);
    mkdirs(dir);
    ksnprintf(p, sizeof p, "%s/dev", dir);
    gen_file(p, gen_blk, (int)(BK_DEV << 24 | a));
    ksnprintf(p, sizeof p, "%s/uevent", dir);
    gen_file(p, gen_blk, (int)(BK_UEVENT << 24 | a));
    ksnprintf(p, sizeof p, "%s/size", dir);
    gen_file(p, gen_disk_size, (int)a);
    ksnprintf(p, sizeof p, "%s/ro", dir);
    gen_file(p, gen_disk_ro, (int)a);
    mkdirs("class/block");
    subsystem_link(dir, "block");
    ksnprintf(t, sizeof t, "../../%s", dir);
    ksnprintf(p, sizeof p, "class/block/%s", d->name);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/block/%u:%u", DEV_MAJOR(d->rdev), DEV_MINOR(d->rdev));
    mklink(p, t);
    if (d->partno) {
        ksnprintf(p, sizeof p, "%s/partition", dir);
        gen_file(p, gen_blk, (int)(BK_PARTITION << 24 | a));
        ksnprintf(p, sizeof p, "%s/start", dir);
        gen_file(p, gen_blk, (int)(BK_START << 24 | a));
        return;
    }
    ksnprintf(p, sizeof p, "block/%s", d->name);
    ksnprintf(t, sizeof t, "../%s", dir);
    mklink(p, t);
    ksnprintf(p, sizeof p, "%s/partscan", dir);
    gen_file(p, gen_blk, (int)(BK_PARTSCAN << 24 | a));
    ksnprintf(p, sizeof p, "%s/ext_range", dir);
    gen_file(p, gen_blk, (int)(BK_EXT_RANGE << 24 | a));
    if (DEV_MAJOR(d->rdev) == LOOP_MAJOR) {
        ksnprintf(p, sizeof p, "%s/loop", dir);
        mkdirs(p);
        ksnprintf(p, sizeof p, "%s/loop/backing_file", dir);
        gen_file(p, gen_loop_file, (int)a);
        /* (umount looks at autoclear: a device that goes by itself is not its to delete) */
        static const char *const lf[] = { "autoclear", "offset", "sizelimit", "dio" };
        for (int i = 0; i < 4; i++) {
            ksnprintf(p, sizeof p, "%s/loop/%s", dir, lf[i]);
            gen_file(p, gen_blk, (int)((uint32_t)(BK_LOOP + i) << 24 | a));
        }
        ksnprintf(p, sizeof p, "%s/loop/partscan", dir);
        gen_file(p, gen_blk, (int)(BK_PARTSCAN << 24 | a));
    }
    if (SWAP && DEV_MAJOR(d->rdev) == ZRAM_MAJOR) {      /* (zram's knobs: mm/swap.c) */
        static const char *const zf[ZA_N] = { "disksize", "comp_algorithm", "reset", "initstate", "mm_stat",
                                             "mem_limit", "max_comp_streams" };
        static const int zm[ZA_N] = { 0644, 0644, 0200, 0444, 0444, 0644, 0644 };
        for (int i = 0; i < ZA_N; i++) {
            ksnprintf(p, sizeof p, "%s/%s", dir, zf[i]);
            rw_file(p, zm[i], zram_file, (int)((uint32_t)i << 24 | a));
        }
    }
    ksnprintf(p, sizeof p, "%s/removable", dir);
    text(p, DEV_MAJOR(d->rdev) == 11 ? "1\n" : "0\n");     /* (a CD drive's, sr: its disc comes and goes) */
    static const char *const q[] = { "logical_block_size", "physical_block_size", "hw_sector_size" };
    ksnprintf(p, sizeof p, "%s/queue", dir);
    mkdirs(p);
    for (unsigned i = 0; i < 3; i++) {
        ksnprintf(p, sizeof p, "%s/queue/%s", dir, q[i]);
        gen_file(p, gen_blk, (int)(BK_LBSIZE << 24 | a));
    }
    ksnprintf(p, sizeof p, "%s/queue/rotational", dir);
    text(p, "0\n");
    static const char *const dq[] = { "discard_max_bytes", "discard_max_hw_bytes", "discard_granularity" };
    for (unsigned i = 0; i < 3; i++) {
        ksnprintf(p, sizeof p, "%s/queue/%s", dir, dq[i]);
        gen_file(p, gen_blk, (int)((i < 2 ? BK_DISCMAX : BK_DISCGRAN) << 24 | a));
    }
}

static void block_uevent(const char *action, struct blkdev *d)
{
    char dir[96], b[512], head[160];
    int k = 0;
    block_dir(d, dir, sizeof dir);
    ksnprintf(head, sizeof head, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=%s", "block", 0);
    uev_add(b, sizeof b, &k, "MAJOR=%llu", 0, DEV_MAJOR(d->rdev));
    uev_add(b, sizeof b, &k, "MINOR=%llu", 0, DEV_MINOR(d->rdev));
    uev_add(b, sizeof b, &k, "DEVNAME=%s", d->name, 0);
    uev_add(b, sizeof b, &k, "DEVTYPE=%s", d->partno ? "partition" : "disk", 0);
    if (d->partno)
        uev_add(b, sizeof b, &k, "PARTN=%llu", 0, (unsigned long long)d->partno);
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

void sysfs_block_add(struct blkdev *d)
{
    if (!sysroot)
        return;                         /* (at boot: sysfs_init makes them all) */
    cred_kernel(1);
    block_device(d);
    cred_kernel(0);
    block_uevent("add", d);
}

void sysfs_block_change(struct blkdev *d)
{
    if (sysroot)
        block_uevent("change", d);
}

/* (a partition's: a disk's own stay, as its slot does) */
void sysfs_block_remove(struct blkdev *d)
{
    if (!sysroot || !d->partno)
        return;
    block_uevent("remove", d);
    static const char *const files[] = { "dev", "uevent", "size", "ro", "subsystem", "partition", "start" };
    char dir[96], p[160];
    block_dir(d, dir, sizeof dir);
    cred_kernel(1);
    for (unsigned k = 0; k < sizeof files / sizeof files[0]; k++) {
        ksnprintf(p, sizeof p, "%s/%s", dir, files[k]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    fs_rmdir(fs_ipath(sysroot), dir);
    ksnprintf(p, sizeof p, "class/block/%s", d->name);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "dev/block/%u:%u", DEV_MAJOR(d->rdev), DEV_MINOR(d->rdev));
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
}

static long gen_rtc(struct inode *ip, char *buf, size_t n)
{
    int t[6];
    rtc_get(t);
    if (ip->arg == 0)
        return ksnprintf(buf, n, "%04d-%02d-%02d\n", t[0], t[1], t[2]);
    if (ip->arg == 1)
        return ksnprintf(buf, n, "%02d:%02d:%02d\n", t[3], t[4], t[5]);
    return put(buf, n, "%llu\n", rtc_epoch());
}

/* an interface's directory: under its PCI function, as Linux's
   (devices/pci0000:00/SLOT/net/NAME, with device -> the function), or
   devices/virtual/net/NAME (lo, a TUN, a userland driver's) */
static void net_dir(char *d, int n, const char *name, const char *slot)
{
    if (slot && *slot)
        ksnprintf(d, n, "devices/pci0000:00/%s/net/%s", slot, name);
    else
        ksnprintf(d, n, "devices/virtual/net/%s", name);
}

static void net_if(const char *name, int index, const char *slot)
{
    char d[96], p[160], t[128];
    net_dir(d, sizeof d, name, slot);
    if (slot && *slot) {
        ksnprintf(p, sizeof p, "%s/device", d);
        mkdirs(d);
        ksnprintf(t, sizeof t, "../../../%s", slot);
        mklink(p, t);
    }
    ksnprintf(p, sizeof p, "%s/statistics", d);
    mkdirs(p);
    struct netdev *nd = netdev_any(index);
    for (int k = 0; k < (nd && tun_is(nd) ? NA_FILES : NA_TUN); k++) {
        ksnprintf(p, sizeof p, "%s/%s", d, net_files[k]);
        gen_file(p, gen_net, index * 32 + k);
    }
    if (nd && nd->bridge) {             /* NAME/bridge/: its settings (net/bridge.c) */
        ksnprintf(p, sizeof p, "%s/bridge", d);
        mkdirs(p);
        for (int k = 0; k < BR_ATTRS; k++) {
            ksnprintf(p, sizeof p, "%s/bridge/%s", d, br_attr_names[k]);
            struct inode *ip = gen_file(p, 0, index * 32 + k);
            if (ip) {
                ip->rw = br_attr_rw;
                ip->mode = S_IFREG | 0644;
            }
        }
    }
    mkdirs("class/net");
    subsystem_link(d, "net");
    ksnprintf(p, sizeof p, "class/net/%s", name);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
}

/* an interface's uevent, as Linux's (netdev_uevent): udevd processes it, and
   networkd manages only links udevd has; one made later (a TAP, rumpnic's
   card) was never seen, so never configured. old: a rename's old name (move) */
static void net_uevent(const char *action, struct netdev *nd, const char *old)
{
    char dir[96], olddir[96], b[512], head[160];
    int k = 0;
    net_dir(dir, sizeof dir, nd->name, nd->slot);
    ksnprintf(head, sizeof head, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    if (old) {
        net_dir(olddir, sizeof olddir, old, nd->slot);
        uev_add(b, sizeof b, &k, "DEVPATH_OLD=/%s", olddir, 0);
    }
    uev_add(b, sizeof b, &k, "SUBSYSTEM=%s", "net", 0);
    uev_add(b, sizeof b, &k, "INTERFACE=%s", nd->name, 0);
    uev_add(b, sizeof b, &k, "IFINDEX=%llu", 0, (unsigned long long)nd->index);
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

static void net_add(struct netdev *nd)
{
    cred_kernel(1);
    net_if(nd->name, nd->index, nd->slot);
    cred_kernel(0);
}

static void net_remove(struct netdev *nd);

void sysfs_net_add(struct netdev *nd)
{
    if (!sysroot || nd->net != net_first())
        return;                         /* (sysfs_init makes the boot ones; one tree, so the first
                                           network namespace's interfaces alone) */
    net_add(nd);
    net_uevent("add", nd, 0);
}

void sysfs_net_remove(struct netdev *nd)
{
    if (!sysroot || nd->net != net_first())
        return;
    net_uevent("remove", nd, 0);
    net_remove(nd);
}

/* renamed (only while down): its entries follow it, and one "move" */
void sysfs_net_rename(struct netdev *nd, const char *old, const char *name)
{
    if (!sysroot || nd->net != net_first()) {
        memcpy(nd->name, name, sizeof nd->name);
        return;
    }
    net_remove(nd);
    memcpy(nd->name, name, sizeof nd->name);
    net_add(nd);
    net_uevent("move", nd, old);
}

static void net_remove(struct netdev *nd)
{
    char d[96], p[160];
    net_dir(d, sizeof d, nd->name, nd->slot);
    cred_kernel(1);
    if (nd->slot[0]) {
        ksnprintf(p, sizeof p, "%s/device", d);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    fs_unlink(fs_ipath(sysroot), p);
    for (int k = 0; k < NA_FILES; k++) {
        ksnprintf(p, sizeof p, "%s/%s", d, net_files[k]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/statistics", d);
    fs_rmdir(fs_ipath(sysroot), p);
    if (nd->bridge) {
        for (int k = 0; k < BR_ATTRS; k++) {
            ksnprintf(p, sizeof p, "%s/bridge/%s", d, br_attr_names[k]);
            fs_unlink(fs_ipath(sysroot), p);
        }
        ksnprintf(p, sizeof p, "%s/bridge", d);
        fs_rmdir(fs_ipath(sysroot), p);
    }
    fs_rmdir(fs_ipath(sysroot), d);
    if (nd->slot[0]) {                  /* (SLOT/net: its function's, empty now) */
        ksnprintf(p, sizeof p, "devices/pci0000:00/%s/net", nd->slot);
        fs_rmdir(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "class/net/%s", nd->name);
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
}

/* a PCI function's files: arg = its place in bus order (pci_nth) * 8 + which */
enum { PCI_UEVENT, PCI_VENDOR, PCI_DEVICE, PCI_CLASS_FILE, PCI_SUBVENDOR, PCI_SUBDEVICE, PCI_REVISION, PCI_FILES, PCI_BOOT_VGA = PCI_FILES };

static long gen_pci(struct inode *ip, char *buf, size_t n)
{
    struct pci_dev d;
    if (pci_nth(ip->arg / 8, &d) < 0)
        return 0;
    uint32_t cls = pci_read32(&d, 0x08) >> 8, sub = pci_read32(&d, 0x2C);
    int k = 0;
    switch (ip->arg % 8) {
    case PCI_UEVENT: {
        const char *drv = pci_driver(&d);
        k = ksnprintf(buf, n, "%s%s%sPCI_CLASS=%X\nPCI_ID=%04X:%04X\nPCI_SUBSYS_ID=%04X:%04X\n"
                      "PCI_SLOT_NAME=0000:%02x:%02x.%x\n", drv ? "DRIVER=" : "", drv ? drv : "", drv ? "\n" : "",
                      cls, d.vendor, d.device, sub & 0xFFFF, sub >> 16, d.bus, d.dev, d.fn);
        break;
    }
    case PCI_VENDOR: k = ksnprintf(buf, n, "0x%04x\n", d.vendor); break;
    case PCI_DEVICE: k = ksnprintf(buf, n, "0x%04x\n", d.device); break;
    case PCI_CLASS_FILE: k = ksnprintf(buf, n, "0x%06x\n", cls); break;
    case PCI_SUBVENDOR: k = ksnprintf(buf, n, "0x%04x\n", sub & 0xFFFF); break;
    case PCI_SUBDEVICE: k = ksnprintf(buf, n, "0x%04x\n", sub >> 16); break;
    case PCI_REVISION: k = ksnprintf(buf, n, "0x%02x\n", pci_read32(&d, 0x08) & 0xFF); break;   /* (libdrm reads it) */
    case PCI_BOOT_VGA: {                /* (mutter's primary GPU) the first VGA controller, as Linux's fallback */
        struct pci_dev v;
        int j = 0;
        while (j < 512 && pci_nth(j, &v) == 0 && (pci_read32(&v, 0x08) >> 16) != 0x0300)
            j++;
        int first = j == (int)(ip->arg / 8);    /* (gated ones too: the GPU a driver process has) */
        k = ksnprintf(buf, n, "%d\n", first);
        break;
    }
    }
    return k < (int)n ? k : (long)n;
}

/* config: the function's configuration space as the device has it (the
   first 256 bytes; as on Linux, the first 64 to whoever is not
   CAP_SYS_ADMIN). Not written here. */
static long pci_config(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct pci_dev d;
    if (write)
        return -EPERM;
    if (pci_nth(ip->arg, &d) < 0)
        return -ENODEV;
    uint64_t end = capable(CAP_SYS_ADMIN) ? 256 : 64;
    if (off >= end)
        return 0;
    if (n > end - off)
        n = end - off;
    for (uint64_t k = 0; k < n; k++)
        ((uint8_t *)buf)[k] = (uint8_t)(pci_read32(&d, (uint8_t)((off + k) & ~3u)) >> ((off + k) & 3) * 8);
    return (long)n;
}

/* driver_override: the driver a device may be given to (only vfio-pci
   is ever given one after boot); by the device's place in bus order */
#define NOVERRIDE 16
static struct { int i; char drv[32]; } overrides[NOVERRIDE];

static char *override_of(int i, int make)
{
    for (int k = 0; k < NOVERRIDE; k++)
        if (overrides[k].drv[0] && overrides[k].i == i)
            return overrides[k].drv;
    for (int k = 0; make && k < NOVERRIDE; k++)
        if (!overrides[k].drv[0]) {
            overrides[k].i = i;
            return overrides[k].drv;
        }
    return 0;
}

/* a short text file's read at off */
static long text_at(const char *t, uint64_t off, void *buf, uint64_t n)
{
    uint64_t len = strlen(t);
    if (off >= len)
        return 0;
    uint64_t k = len - off < n ? len - off : n;
    memcpy(buf, t + off, k);
    return (long)k;
}

/* what was written, without its newline, if it fits in out */
static int written(const void *buf, uint64_t n, char *out, size_t size)
{
    if (n && ((const char *)buf)[n - 1] == '\n')
        n--;
    if (n >= size)
        return -EINVAL;
    memcpy(out, buf, n);
    out[n] = 0;
    return 0;
}

static long pci_override(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    char *o = override_of(ip->arg, 0);
    if (!write) {
        char t[40];
        ksnprintf(t, sizeof t, "%s\n", o ? o : "(null)");
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[32];
    if (off != 0 || written(buf, n, want, sizeof want) < 0)
        return -EINVAL;
    if (!want[0]) {
        if (o)
            o[0] = 0;                   /* (cleared) */
        return (long)n;
    }
    if (!o && !(o = override_of(ip->arg, 1)))
        return -ENOMEM;
    memcpy(o, want, sizeof want);
    return (long)n;
}

/* a slot written (drivers_probe, bind): the device there given to the
   gate when its driver_override says vfio-pci; probe (arg 0) passes over
   one that says nothing, bind (arg 1) refuses it */
static long pci_bind(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    if (!write)
        return -EINVAL;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[32];
    if (off != 0 || written(buf, n, want, sizeof want) < 0)
        return -EINVAL;
    struct pci_dev d;
    for (int i = 0; i < 512 && pci_nth(i, &d) == 0; i++) {
        char slot[16];
        ksnprintf(slot, sizeof slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
        if (strcmp(slot, want) != 0)
            continue;
        const char *o = override_of(i, 0);
        if (!o || strcmp(o, "vfio-pci") != 0)
            return ip->arg ? -ENODEV : (long)n;   /* (no kernel driver probes after boot) */
        const char *drv = pci_driver(&d);
        if (drv)
            return ip->arg || strcmp(drv, "vfio-pci") != 0 ? -EBUSY : (long)n;
        long r = vfio_bind(&d);
        return r < 0 ? r : (long)n;
    }
    return -ENODEV;
}

/* vfio-pci's unbind, a slot written: that gated device given back, when
   nobody holds it (dev/vfio.c: vfio_unbind); no kernel driver takes it.
   A kernel driver's (e1000's): it lets the device go, if it can */
static long pci_unbind(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (!write)
        return -EINVAL;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[32];
    if (off != 0 || written(buf, n, want, sizeof want) < 0)
        return -EINVAL;
    struct pci_dev d;
    for (int i = 0; i < 512 && pci_nth(i, &d) == 0; i++) {
        char slot[16];
        ksnprintf(slot, sizeof slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
        if (strcmp(slot, want) != 0)
            continue;
        const char *drv = pci_driver(&d);
        long r = ip->arg == 0 ? (drv && strcmp(drv, "vfio-pci") == 0 ? vfio_unbind(&d) : -ENODEV)
                              : (drv && strcmp(drv, "vfio-pci") != 0 ? pci_release(&d) : -ENODEV);
        return r < 0 ? r : (long)n;     /* (arg 1: a kernel driver's unbind: let go if it can) */
    }
    return -ENODEV;
}

static long gen_console_active(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "tty0\n");
}

/* /sys/class/tty/tty0/active: the console the screen shows ("tty2") */
static long gen_active(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    int c = tty_ep_console(EP_SCREEN);
    return c ? ksnprintf(buf, n, "tty%d\n", c) : ksnprintf(buf, n, "\n");
}

/* /sys/class/tty/ttySk/rainyday_console: the console serial port k is on
   (0: none); written, the port moves there (root) */
static long serial_console(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int ep = 1 + ip->arg;
    if (!write) {
        char t[16];
        ksnprintf(t, sizeof t, "%d\n", tty_ep_console(ep));
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[8];
    if (off != 0 || written(buf, n, want, sizeof want) < 0)
        return -EINVAL;
    int c = 0;
    for (char *q = want; *q; q++) {
        if (*q < '0' || *q > '9')
            return -EINVAL;
        c = c * 10 + (*q - '0');
    }
    long r = tty_attach(ep, c);
    return r < 0 ? r : (long)n;
}

static void rw_file(const char *path, int mode, long (*rw)(struct inode *, uint64_t, void *, uint64_t, int),
                    int arg)
{
    struct inode *ip = 0;
    if (fs_create(fs_ipath(sysroot), path, S_IFREG | (uint32_t)mode, &ip) < 0 && !ip)
        return;
    ip->rw = rw;
    ip->arg = arg;
}

/* /sys/kernel/mm/transparent_hugepage/enabled and defrag (ticket 0107):
   Linux's "always [madvise] never" form, the setting in brackets; enabled
   written (as root) sets mm/uvm.c's thp_enabled. defrag: no compaction
   here, so only shown */
extern int thp_enabled;
static long thp_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    static const char *const forms[3] = { "always madvise [never]\n", "always [madvise] never\n",
                                          "[always] madvise never\n" };
    if (ip->arg == 1) {                 /* defrag */
        if (!write)
            return text_at("always defer defer+madvise madvise [never]\n", off, buf, n);
        return -EINVAL;
    }
    if (!write)
        return text_at(forms[thp_enabled], off, buf, n);
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[16];
    if (off != 0 || written(buf, n, want, sizeof want) < 0)
        return -EINVAL;
    if (strcmp(want, "always") == 0)
        thp_enabled = 2;
    else if (strcmp(want, "madvise") == 0)
        thp_enabled = 1;
    else if (strcmp(want, "never") == 0)
        thp_enabled = 0;
    else
        return -EINVAL;
    return (long)n;
}

/* /sys/power/state: the sleep states there are ("mem": S3); "mem"
   written, the machine sleeps until woken (power.c) */
static long power_state(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (!write)
        return text_at(pm_can_suspend() ? (pm_can_hibernate() ? "mem disk\n" : "mem\n")
                                        : pm_can_hibernate() ? "disk\n" : "\n", off, buf, n);
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[16];
    if (off != 0 || written(buf, n, want, sizeof want) < 0 || (strcmp(want, "mem") != 0 && strcmp(want, "disk") != 0))
        return -EINVAL;
    long r = strcmp(want, "disk") == 0 ? pm_hibernate() : pm_suspend();
    return r < 0 ? r : (long)n;
}

/* /sys/power/resume: the disk hibernation goes to, as major:minor (Linux's);
   written as that or as a name (vdb, /dev/vdb) */
static long power_resume(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    char t[40];
    if (!write) {
        struct blkdev *d = pm_resume_name()[0] ? blk_named(pm_resume_name()) : 0;
        ksnprintf(t, sizeof t, "%u:%u\n", d ? d->rdev >> 8 : 0, d ? d->rdev & 0xFF : 0);
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (off != 0 || written(buf, n, t, sizeof t) < 0)
        return -EINVAL;
    unsigned maj = 0, min = 0;
    const char *c = t;
    int colon = 0;
    for (; *c >= '0' && *c <= '9'; c++)
        maj = maj * 10 + (unsigned)(*c - '0');
    if (*c == ':' && c > t) {
        colon = 1;
        for (c++; *c >= '0' && *c <= '9'; c++)
            min = min * 10 + (unsigned)(*c - '0');
    }
    struct blkdev *d = colon && !*c ? blk_find(DEV(maj, min)) : blk_named(t);
    if (!d)
        return -ENODEV;
    pm_set_resume(d->name);
    return (long)n;
}

/* /sys/power/resume_offset: a swap file's header on the resume disk, in
   pages (Linux's; 0: the swap area is the disk or partition itself) */
static long power_resume_offset(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    char t[32];
    if (!write) {
        ksnprintf(t, sizeof t, "%llu\n", (unsigned long long)pm_resume_offset());
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (off != 0 || written(buf, n, t, sizeof t) < 0)
        return -EINVAL;
    uint64_t v = 0;
    const char *c = t;
    for (; *c >= '0' && *c <= '9'; c++)
        v = v * 10 + (uint64_t)(*c - '0');
    if (c == t || *c)
        return -EINVAL;
    pm_set_resume_offset(v);
    return (long)n;
}

/* the clock's wake alarm (rtcwake): seconds since 1970, "+N", 0 */
static long rtc_alarm_file(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    char t[32];
    if (!write) {
        long k = rtc_wakealarm(0, 0, t, sizeof t);
        return text_at(k > 0 ? t : "", off, buf, n);
    }
    if (!capable(CAP_SYS_TIME))
        return -EACCES;
    if (off != 0 || written(buf, n, t, sizeof t) < 0)
        return -EINVAL;
    long r = rtc_wakealarm(t, 1, 0, 0);
    return r < 0 ? r : (long)n;
}

/* firmware/acpi/tables/NAME: the table, as the firmware gave it (root only) */
static long acpi_table_file(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    char name[8];
    const void *t;
    uint32_t len;
    if (write)
        return -EACCES;
    if (arch_acpi_table(ip->arg, name, &t, &len) != 0)
        return -ENOENT;
    if (off >= len)
        return 0;
    if (n > len - off)
        n = len - off;
    memcpy(buf, (const char *)t + off, n);
    return (long)n;
}

static void acpi_tables(void)
{
    char name[8], path[48];
    const void *t;
    uint32_t len;
    int r;
    for (int i = 0; (r = arch_acpi_table(i, name, &t, &len)) >= 0; i++)
        if (r == 0) {
            ksnprintf(path, sizeof path, "firmware/acpi/tables/%s", name);
            mkdirs("firmware/acpi/tables");
            rw_file(path, 0400, acpi_table_file, i);
        }
}

/* /sys/firmware/dmi/tables: SMBIOS's entry point (arg 0) and its structures (1), as Linux's (root's only:
   serial numbers); dmidecode reads them */
static long dmi_table_file(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    const void *ep, *t;
    uint32_t eplen, tlen;
    if (write)
        return -EACCES;
    if (arch_smbios(&ep, &eplen, &t, &tlen) != 0)
        return -ENOENT;
    const void *p = ip->arg ? t : ep;
    uint32_t len = ip->arg ? tlen : eplen;
    if (off >= len)
        return 0;
    if (n > len - off)
        n = len - off;
    memcpy(buf, (const char *)p + off, n);
    return (long)n;
}

/* SMBIOS structure type's (its first) string number at offset k of its formatted area: into out ("" none) */
static void dmi_string(const uint8_t *t, uint32_t tlen, int type, uint32_t k, char *out, size_t room)
{
    out[0] = 0;
    for (uint32_t at = 0; at + 4 <= tlen;) {
        uint8_t ty = t[at], hl = t[at + 1];
        if (hl < 4 || at + hl > tlen)
            return;
        uint32_t s = at + hl, end = s;  /* (its strings: each ending in 0, the set in two) */
        while (end + 1 < tlen && (t[end] || t[end + 1]))
            end++;
        if (ty == type) {
            uint8_t want = k < hl ? t[at + k] : 0;
            for (uint32_t i = 1, p = s; want && p < end + 1; i++) {
                size_t l = 0;
                while (p + l < tlen && t[p + l])
                    l++;
                if (i == want) {
                    size_t c = l < room - 1 ? l : room - 1;
                    memcpy(out, t + p, c);
                    out[c] = 0;
                    while (c && out[c - 1] == ' ')      /* (firmware pads them) */
                        out[--c] = 0;
                    return;
                }
                p += l + 1;
            }
            return;
        }
        if (ty == 127)                  /* (end of table) */
            return;
        at = end + 2;
    }
}

/* /sys/firmware/efi: there when UEFI started the kernel, as Linux's (what
   systemd, grub-install, bootctl and os-prober test to tell UEFI from BIOS).
   fw_platform_size, and efivars/ empty: the firmware's runtime services
   are not used, so efivarfs is not offered (its mount: ENODEV) and no
   variable can be read or written (grub-install: "EFI variables are not
   supported on this system", a warning; efibootmgr fails) */
static void efi_files(void)
{
    if (!boot.efi)
        return;
    mkdirs("firmware/efi/efivars");
    text("firmware/efi/fw_platform_size", "%d\n", boot.efi);
}

/* /sys/firmware/dmi/tables and /sys/class/dmi/id: the identity strings anyone may read (Linux's: the
   serial numbers and the UUID root's only, left out here) */
static void dmi_files(void)
{
    const void *ep, *tp;
    uint32_t eplen, tlen;
    if (arch_smbios(&ep, &eplen, &tp, &tlen) != 0)
        return;
    mkdirs("firmware/dmi/tables");
    rw_file("firmware/dmi/tables/smbios_entry_point", 0400, dmi_table_file, 0);
    rw_file("firmware/dmi/tables/DMI", 0400, dmi_table_file, 1);
    static const struct { const char *name; int type; uint32_t k; } id[] = {
        { "bios_vendor", 0, 4 }, { "bios_version", 0, 5 }, { "bios_date", 0, 8 },
        { "sys_vendor", 1, 4 }, { "product_name", 1, 5 }, { "product_version", 1, 6 }, { "product_family", 1, 0x1A },
        { "board_vendor", 2, 4 }, { "board_name", 2, 5 }, { "board_version", 2, 6 },
        { "chassis_vendor", 3, 4 }, { "chassis_version", 3, 6 } };
    /* devices/virtual/dmi/id, class/dmi/id a link to it (as Linux's:
       sd-device takes a class's entries as links; a directory there it
       finds in a full scan but not by subsystem) */
#define DMI_ID "devices/virtual/dmi/id"
    mkdirs(DMI_ID);
    char v[128], path[64], alias[256];
    static const char *const tag[] = { "bvn", "bvr", "bd", "svn", "pn", "pvr", "pfa", "rvn", "rn", "rvr",
                                       "cvn", "cvr" };
    int a = ksnprintf(alias, sizeof alias, "dmi");
    for (unsigned i = 0; i < sizeof id / sizeof id[0]; i++) {
        dmi_string(tp, tlen, id[i].type, id[i].k, v, sizeof v);
        ksnprintf(path, sizeof path, DMI_ID "/%s", id[i].name);
        text(path, "%s\n", v);
        if (a < (int)sizeof alias - 1)
            a += ksnprintf(alias + a, sizeof alias - (size_t)a, ":%s", tag[i]);
        for (const char *c = v; *c && a < (int)sizeof alias - 2; c++)
            if (*c > ' ' && *c < 0x7F && *c != ':')     /* (Linux's dmi_id ascii_filter) */
                alias[a++] = *c;
        alias[a < (int)sizeof alias ? a : (int)sizeof alias - 1] = 0;
    }
    if (a < (int)sizeof alias - 1)
        alias[a++] = ':', alias[a] = 0;
    text(DMI_ID "/modalias", "%s\n", alias);
    text(DMI_ID "/uevent", "MODALIAS=%s\n", alias);
    mkdirs("class/dmi");
    subsystem_link(DMI_ID, "dmi");
    mklink("class/dmi/id", "../../" DMI_ID);
#undef DMI_ID
}

/* pm_freeze_timeout: how long the driver processes are waited for (ms) */
static long power_timeout(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    char t[24];
    if (!write) {
        ksnprintf(t, sizeof t, "%u\n", vfio_pm_timeout());
        return text_at(t, off, buf, n);
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (off != 0 || written(buf, n, t, sizeof t) < 0)
        return -EINVAL;
    uint64_t v = 0;
    const char *c = t;
    for (; *c >= '0' && *c <= '9' && v < 100000000; c++)
        v = v * 10 + (uint64_t)(*c - '0');
    if (*c || c == t || v > 3600000)
        return -EINVAL;
    vfio_pm_set_timeout((uint32_t)v);
    return (long)n;
}

/* mem_sleep: what "mem" means, only "deep" (S3) */
static long power_mem_sleep(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (!write)
        return text_at(pm_can_suspend() ? "[deep]\n" : "\n", off, buf, n);
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    char want[16];
    if (off != 0 || written(buf, n, want, sizeof want) < 0 || strcmp(want, "deep") != 0 || !pm_can_suspend())
        return -EINVAL;
    return (long)n;
}

static const char *const pci_files[PCI_FILES] = { "uevent", "vendor", "device", "class", "subsystem_vendor",
                                                 "subsystem_device", "revision" };

/* the function at place i (pci_nth): devices/pci0000:00/SLOT, its files and links */
static void pci_function(int i, const struct pci_dev *dp)
{
    struct pci_dev d = *dp;
    char slot[16], dir[64], p[96], t[96];
    ksnprintf(slot, sizeof slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
    ksnprintf(dir, sizeof dir, "devices/pci0000:00/%s", slot);
    mkdirs(dir);
    for (int k = 0; k < PCI_FILES; k++) {
        ksnprintf(p, sizeof p, "%s/%s", dir, pci_files[k]);
        gen_file(p, gen_pci, i * 8 + k);
    }
    if ((pci_read32(&d, 0x08) >> 16) == 0x0300) {   /* boot_vga: VGA controllers only, as Linux */
        ksnprintf(p, sizeof p, "%s/boot_vga", dir);
        gen_file(p, gen_pci, i * 8 + PCI_BOOT_VGA);
    }
    ksnprintf(p, sizeof p, "%s/driver_override", dir);
    rw_file(p, 0644, pci_override, i);
    ksnprintf(p, sizeof p, "%s/config", dir);
    rw_file(p, 0444, pci_config, i);
    ksnprintf(p, sizeof p, "bus/pci/devices/%s", slot);
    ksnprintf(t, sizeof t, "../../../%s", dir);
    mklink(p, t);
    ksnprintf(p, sizeof p, "%s/subsystem", dir);   /* (libdrm: "pci" names the bus) */
    mklink(p, "../../../bus/pci");
    int grp = pci_group(&d);            /* its isolation group, with an IOMMU (ticket 0036) */
    if (grp >= 0) {
        ksnprintf(p, sizeof p, "kernel/iommu_groups/%d/devices", grp);
        mkdirs(p);
        ksnprintf(p, sizeof p, "kernel/iommu_groups/%d/devices/%s", grp, slot);
        ksnprintf(t, sizeof t, "../../../../%s", dir);
        mklink(p, t);
        ksnprintf(p, sizeof p, "%s/iommu_group", dir);
        ksnprintf(t, sizeof t, "../../../kernel/iommu_groups/%d", grp);
        mklink(p, t);
    }
}

static void pci_functions(void)
{
    struct pci_dev d;
    mkdirs("bus/pci/devices");
    mkdirs("bus/usb/devices");          /* (libusb's init fails without it, even with no USB at all) */
    mkdirs("devices/usb");
    for (int i = 0; i < 512 && pci_nth(i, &d) == 0; i++)
        pci_function(i, &d);
    mkdirs("kernel/iommu_groups");
    rw_file("bus/pci/drivers_probe", 0200, pci_bind, 0);
    mkdirs("bus/pci/drivers/vfio-pci");
    rw_file("bus/pci/drivers/vfio-pci/bind", 0200, pci_bind, 1);
    rw_file("bus/pci/drivers/vfio-pci/unbind", 0200, pci_unbind, 0);
    mkdirs("bus/pci/drivers/e1000");
    rw_file("bus/pci/drivers/e1000/unbind", 0200, pci_unbind, 1);
    mkdirs("bus/pci/drivers/virtio-pci");
    rw_file("bus/pci/drivers/virtio-pci/unbind", 0200, pci_unbind, 1);
}

static void pci_uevent(const char *action, const struct pci_dev *d);

/* hotplug (acpi: a slot's Notify): the function at place i came, or is
   going (its files gone, then the remove uevent); what mdev, udevd and a
   driver manager (rainyday-gpud, a NIC's) hear */
void sysfs_pci_add(int i)
{
    struct pci_dev d;
    if (!sysroot || pci_nth(i, &d) < 0)
        return;
    cred_kernel(1);
    pci_function(i, &d);
    cred_kernel(0);
    pci_uevent("add", &d);
}

void sysfs_pci_remove(int i)
{
    struct pci_dev d;
    if (!sysroot || pci_nth(i, &d) < 0)
        return;
    char slot[16], dir[64], p[96];
    ksnprintf(slot, sizeof slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
    ksnprintf(dir, sizeof dir, "devices/pci0000:00/%s", slot);
    cred_kernel(1);
    static const char *const more[] = { "driver_override", "config", "subsystem", "iommu_group", "boot_vga" };
    for (int k = 0; k < PCI_FILES + 5; k++) {
        ksnprintf(p, sizeof p, "%s/%s", dir, k < PCI_FILES ? pci_files[k] : more[k - PCI_FILES]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    int grp = pci_group(&d);
    if (grp >= 0) {
        ksnprintf(p, sizeof p, "kernel/iommu_groups/%d/devices/%s", grp, slot);
        fs_unlink(fs_ipath(sysroot), p);
    }
    fs_rmdir(fs_ipath(sysroot), dir);
    ksnprintf(p, sizeof p, "bus/pci/devices/%s", slot);
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
    pci_uevent("remove", &d);
}

/* ---- DRM devices served by a process (dev/dri.c) ---------------------
   cardN and renderD(128+N) as Linux lays them out: under their PCI
   function (devices/pci0000:00/SLOT/drm/NAME, with device -> the function)
   when the server named its gated device, else under devices/virtual/drm;
   each with dev, uevent (DEVNAME=dri/NAME, DEVTYPE=drm_minor) and
   subsystem -> class/drm; and class/drm/NAME, dev/char/226:MINOR. Made
   when a server registers, gone when it ends (generated files: a server
   restarted many times uses up nothing). */
static long gen_drm(struct inode *ip, char *buf, size_t n)
{
    uint32_t minor = (uint32_t)ip->arg >> 1;
    int k;
    if (ip->arg & 1)
        k = ksnprintf(buf, n, "MAJOR=226\nMINOR=%u\nDEVNAME=dri/%s%u\nDEVTYPE=drm_minor\n", minor,
                      minor >= 128 ? "renderD" : "card", minor);
    else
        k = ksnprintf(buf, n, "226:%u\n", minor);
    return k < (int)n ? k : (long)n;
}

static void drm_paths(uint32_t minor, const char *slot, char *dir, char *name, size_t n)
{
    ksnprintf(name, 16, "%s%u", minor >= 128 ? "renderD" : "card", minor);
    if (slot)
        ksnprintf(dir, n, "devices/pci0000:00/%s/drm/%s", slot, name);
    else
        ksnprintf(dir, n, "devices/virtual/drm/%s", name);
}

/* the hotplug event for it, as Linux's kobject_uevent sends to netlink
   (NETLINK_KOBJECT_UEVENT, group 1): "ACTION@DEVPATH", then KEY=VALUE
   strings, each ended by a NUL. What udevd and libudev (Xorg, Weston,
   wlroots) listen to for a card coming, going, or a display plugged in
   (change with HOTPLUG=1). uevent_seq: declared above, with the block devices */

/* one "KEY=value" (a NUL after it) at *k, if it fits: *k past the end if
   not (the message then not sent: never a size that wraps, 0032) */
static void uev_add(char *b, size_t size, int *k, const char *fmt, const char *s, unsigned long long n)
{
    if (*k < 0 || (size_t)*k >= size) {
        *k = (int)size + 1;
        return;
    }
    int w = s ? ksnprintf(b + *k, size - (size_t)*k, fmt, s, n) : ksnprintf(b + *k, size - (size_t)*k, fmt, n);
    *k += w + 1;
}

static void drm_uevent(const char *action, uint32_t minor, const char *dir, int hotplug)
{
    char b[512];
    int k = 0;
    char head[160];
    ksnprintf(head, sizeof head, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=drm", 0, 0);
    uev_add(b, sizeof b, &k, "MAJOR=226", 0, 0);
    uev_add(b, sizeof b, &k, "MINOR=%llu", 0, minor);
    uev_add(b, sizeof b, &k, minor >= 128 ? "DEVNAME=dri/renderD%llu" : "DEVNAME=dri/card%llu", 0, minor);
    uev_add(b, sizeof b, &k, "DEVTYPE=drm_minor", 0, 0);
    if (hotplug)
        uev_add(b, sizeof b, &k, "HOTPLUG=1", 0, 0);
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

/* ---- sound cards and video devices served by a process (dev/dri.c), as
   Linux's classes: devices/virtual/sound/cardN (number; its uevent written
   "change" by udev's 78-sound-card.rules once controlCN is there: then
   SOUND_INITIALIZED, what PipeWire and PulseAudio wait for) with
   controlCN, pcmCND0p, pcmCND0c under it, and devices/virtual/video4linux/
   videoN (index); each node with dev, uevent (MAJOR, MINOR, DEVNAME) and
   subsystem -> class/sound or class/video4linux; class/ and dev/char/
   links to them. Made when a server registers, gone when it ends. */
enum { CL_CARD, CL_NUMBER, CL_DEV, CL_UEVENT, CL_INDEX };
static void usbif_add(const struct sysfs_usbif *u, char *dir, size_t n);
static void usbif_remove(const struct sysfs_usbif *u);

/* "../" for each of path's parts, then to */
static void up_to(char *t, size_t n, const char *path, const char *to)
{
    size_t o = 0;
    for (const char *c = path; *c && o + 4 < n; c++)
        if (c == path || c[-1] == '/') {
            memcpy(t + o, "../", 3);
            o += 3;
        }
    ksnprintf(t + o, n - o, "%s", to);
}

/* where a class's devices go: under the USB interface, or devices/virtual */
static void class_base(char *dir, size_t n, const struct sysfs_usbif *usb, const char *cls, const char *name)
{
    char b[96];
    if (usb)
        ksnprintf(b, sizeof b, "devices/usb/%s/%s:%d.%d", usb->name, usb->name, usb->config, usb->ifno);
    else
        ksnprintf(b, sizeof b, "devices/virtual");
    ksnprintf(dir, n, "%s/%s/%s", b, cls, name);
}
static const struct { const char *fmt; uint32_t sub; } snd_nodes[] = {
    { "controlC%d", 0 }, { "pcmC%dD0p", 16 }, { "pcmC%dD0c", 24 } };

/* arg: what << 20 | video << 19 | minor (the card's number for CL_CARD, CL_NUMBER) */
static long gen_class(struct inode *ip, char *buf, size_t n)
{
    uint32_t a = (uint32_t)ip->arg, minor = a & 0x7FFFF, video = a >> 19 & 1;
    int k = 0;
    char name[24];
    if (video)
        ksnprintf(name, sizeof name, "video%u", minor);
    else
        for (unsigned i = 0; i < 3; i++)
            if (minor % 32 == snd_nodes[i].sub)
                ksnprintf(name, sizeof name, snd_nodes[i].fmt, (int)(minor / 32));
    switch (a >> 20) {
    case CL_CARD: k = 0; break;
    case CL_NUMBER: k = ksnprintf(buf, n, "%u\n", minor); break;
    case CL_INDEX: k = ksnprintf(buf, n, "0\n"); break;
    case CL_DEV: k = ksnprintf(buf, n, "%u:%u\n", video ? 81u : 116u, minor); break;
    default:
        k = ksnprintf(buf, n, "MAJOR=%u\nMINOR=%u\nDEVNAME=%s%s\n", video ? 81u : 116u, minor, video ? "" : "snd/", name);
    }
    return k < (int)n ? k : (long)n;
}

/* an event for dir (major 0: a node-less device, the card) */
static void class_uevent(const char *action, const char *dir, const char *subsys, uint32_t major, uint32_t minor,
                         const char *devname)
{
    char b[512], head[160];
    int k = 0;
    ksnprintf(head, sizeof head, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=%s", subsys, 0);
    if (major) {
        uev_add(b, sizeof b, &k, "MAJOR=%llu", 0, major);
        uev_add(b, sizeof b, &k, "MINOR=%llu", 0, minor);
        uev_add(b, sizeof b, &k, "DEVNAME=%s", devname, 0);
    }
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

/* one node's directory (dev, uevent, subsystem), its class and dev/char links */
static void class_node(const char *dir, const char *name, const char *cls, uint32_t major, uint32_t minor,
                       int video)
{
    char p[192], t[192];
    mkdirs(dir);
    ksnprintf(p, sizeof p, "%s/dev", dir);
    gen_file(p, gen_class, (int)(CL_DEV << 20 | video << 19 | minor));
    ksnprintf(p, sizeof p, "%s/uevent", dir);
    gen_file(p, gen_class, (int)(CL_UEVENT << 20 | video << 19 | minor));
    if (video) {
        ksnprintf(p, sizeof p, "%s/index", dir);
        gen_file(p, gen_class, (int)(CL_INDEX << 20 | video << 19 | minor));
    }
    ksnprintf(p, sizeof p, "class/%s", cls);
    up_to(t, sizeof t, dir, p);
    ksnprintf(p, sizeof p, "%s/subsystem", dir);
    mklink(p, t);
    mkdirs("class");
    ksnprintf(p, sizeof p, "class/%s", cls);
    mkdirs(p);
    ksnprintf(p, sizeof p, "class/%s/%s", cls, name);
    ksnprintf(t, sizeof t, "../../%s", dir);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/char/%u:%u", major, minor);
    mklink(p, t);
}

static void class_node_gone(const char *dir, const char *name, const char *cls, uint32_t major, uint32_t minor)
{
    static const char *const files[] = { "dev", "uevent", "subsystem", "index", "number" };
    char p[192];
    for (unsigned k = 0; k < sizeof files / sizeof files[0]; k++) {
        ksnprintf(p, sizeof p, "%s/%s", dir, files[k]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    fs_rmdir(fs_ipath(sysroot), dir);
    ksnprintf(p, sizeof p, "class/%s/%s", cls, name);
    fs_unlink(fs_ipath(sysroot), p);
    if (major) {
        ksnprintf(p, sizeof p, "dev/char/%u:%u", major, minor);
        fs_unlink(fs_ipath(sysroot), p);
    }
}

void sysfs_class_add(int kind, int n, const struct sysfs_usbif *usb)
{
    if (!sysroot || n < 0)
        return;
    char dir[160], node[192], name[24], p[192], t[192], dn[32];
    cred_kernel(1);
    if (usb)
        usbif_add(usb, p, sizeof p);
    if (kind != DRIHOST_KIND_SOUND) {
        ksnprintf(name, sizeof name, "video%d", n);
        class_base(dir, sizeof dir, usb, "video4linux", name);
        class_node(dir, name, "video4linux", 81, (uint32_t)n, 1);
        cred_kernel(0);
        class_uevent("add", dir, "video4linux", 81, (uint32_t)n, name);
        return;
    }
    ksnprintf(name, sizeof name, "card%d", n);
    class_base(dir, sizeof dir, usb, "sound", name);
    mkdirs(dir);                        /* the card: no node of its own */
    ksnprintf(p, sizeof p, "%s/uevent", dir);
    gen_file(p, gen_class, (int)(CL_CARD << 20 | n));
    ksnprintf(p, sizeof p, "%s/number", dir);
    gen_file(p, gen_class, (int)(CL_NUMBER << 20 | n));
    ksnprintf(p, sizeof p, "%s/subsystem", dir);
    up_to(t, sizeof t, dir, "class/sound");
    mklink(p, t);
    mkdirs("class/sound");
    ksnprintf(p, sizeof p, "class/sound/%s", name);
    ksnprintf(t, sizeof t, "../../%s", dir);
    mklink(p, t);
    cred_kernel(0);
    class_uevent("add", dir, "sound", 0, 0, 0);
    for (unsigned i = 0; i < 3; i++) {
        uint32_t minor = (uint32_t)n * 32 + snd_nodes[i].sub;
        char nn[24];
        ksnprintf(nn, sizeof nn, snd_nodes[i].fmt, n);
        ksnprintf(node, sizeof node, "%s/%s", dir, nn);
        cred_kernel(1);
        class_node(node, nn, "sound", 116, minor, 0);
        cred_kernel(0);
        ksnprintf(dn, sizeof dn, "snd/%s", nn);
        class_uevent("add", node, "sound", 116, minor, dn);
    }
}

void sysfs_class_remove(int kind, int n, const struct sysfs_usbif *usb)
{
    if (!sysroot || n < 0)
        return;
    char dir[160], node[192], name[24], dn[32], p[192];
    if (kind != DRIHOST_KIND_SOUND) {
        ksnprintf(name, sizeof name, "video%d", n);
        class_base(dir, sizeof dir, usb, "video4linux", name);
        cred_kernel(1);
        class_node_gone(dir, name, "video4linux", 81, (uint32_t)n);
        cred_kernel(0);
        class_uevent("remove", dir, "video4linux", 81, (uint32_t)n, name);
    } else {
        ksnprintf(name, sizeof name, "card%d", n);
        class_base(dir, sizeof dir, usb, "sound", name);
        for (unsigned i = 0; i < 3; i++) {
            uint32_t minor = (uint32_t)n * 32 + snd_nodes[i].sub;
            char nn[24];
            ksnprintf(nn, sizeof nn, snd_nodes[i].fmt, n);
            ksnprintf(node, sizeof node, "%s/%s", dir, nn);
            cred_kernel(1);
            class_node_gone(node, nn, "sound", 116, minor);
            cred_kernel(0);
            ksnprintf(dn, sizeof dn, "snd/%s", nn);
            class_uevent("remove", node, "sound", 116, minor, dn);
        }
        cred_kernel(1);
        class_node_gone(dir, name, "sound", 0, 0);
        cred_kernel(0);
        class_uevent("remove", dir, "sound", 0, 0, 0);
    }
    if (usb) {                          /* (the class's directory; the interface; the device, gone first) */
        size_t l = strlen(dir);
        while (l && dir[l - 1] != '/')
            l--;
        if (l)
            dir[l - 1] = 0;
        cred_kernel(1);
        fs_rmdir(fs_ipath(sysroot), dir);
        cred_kernel(0);
        usbif_remove(usb);
        ksnprintf(p, sizeof p, "devices/usb/%s", usb->name);
        cred_kernel(1);
        fs_rmdir(fs_ipath(sysroot), p);
        cred_kernel(0);
    }
}

/* ---- power supplies: ACPI's batteries and AC adapter (acpi/power.h), as
   Linux's power_supply class: devices/LNXSYSTM:00/LNXSYBUS:00/HID:NN/
   power_supply/NAME, one file an attribute, asked of the firmware when
   read; uevent's POWER_SUPPLY_* lines are what UPower reads */
#define NPSATTR 24
static char ps_attr[4][NPSATTR][24];

static void ps_dir(int i, char *d, size_t n)
{
    ksnprintf(d, n, "devices/LNXSYSTM:00/LNXSYBUS:00/%s:%02d/power_supply/%s",
              acpi_power_battery(i) ? "PNP0C0A" : "ACPI0003", i, acpi_power_name(i));
}

/* attribute j of supply i's value: its line's text after "name=" */
static long gen_ps(struct inode *ip, char *buf, size_t n)
{
    int i = ip->arg / NPSATTR, j = ip->arg % NPSATTR;
    char *t = kmalloc(1024);
    if (!t)
        return -ENOMEM;
    long len = acpi_power_attrs(i, t, 1023), out = 0;
    t[len < 0 ? 0 : len] = 0;
    size_t an = strlen(ps_attr[i][j]);
    for (char *l = t; *l;) {
        char *e = l;
        while (*e && *e != '\n')
            e++;
        if ((size_t)(e - l) > an && l[an] == '=' && strncmp(l, ps_attr[i][j], an) == 0) {
            size_t k = (size_t)(e - l) - an - 1;
            if (k + 1 > n)
                k = n ? n - 1 : 0;
            memcpy(buf, l + an + 1, k);
            buf[k] = '\n';
            out = (long)k + 1;
            break;
        }
        l = *e ? e + 1 : e;
    }
    kfree(t);
    return out;
}

/* the uevent's lines: POWER_SUPPLY_NAME, then each attribute's, the name upper case */
static long ps_uevent_text(int i, char *buf, size_t n, char sep)
{
    char *t = kmalloc(1024);
    if (!t)
        return 0;
    long len = acpi_power_attrs(i, t, 1023);
    t[len < 0 ? 0 : len] = 0;
    long k = ksnprintf(buf, n, "POWER_SUPPLY_NAME=%s%c", acpi_power_name(i), sep);
    for (char *l = t; *l && (size_t)k + 64 < n;) {
        k += ksnprintf(buf + k, n - (size_t)k, "POWER_SUPPLY_");
        for (; *l && *l != '=' && (size_t)k + 1 < n; l++)
            buf[k++] = *l >= 'a' && *l <= 'z' ? (char)(*l - 32) : *l;
        for (; *l && *l != '\n' && (size_t)k + 1 < n; l++)
            buf[k++] = *l;
        buf[k++] = sep;
        if (*l)
            l++;
    }
    kfree(t);
    return k;
}

static long gen_ps_uevent(struct inode *ip, char *buf, size_t n)
{
    return ps_uevent_text(ip->arg, buf, n, '\n');
}

void sysfs_power_changed(int i)
{
    if (i < 0 || i >= acpi_power_count() || i >= 4)
        return;
    char d[128], *b = kmalloc(1536);
    if (!b)
        return;
    ps_dir(i, d, sizeof d);
    int k = ksnprintf(b, 1536, "change@/%s", d) + 1;
    k += ksnprintf(b + k, 1536 - (size_t)k, "ACTION=change") + 1;
    k += ksnprintf(b + k, 1536 - (size_t)k, "DEVPATH=/%s", d) + 1;
    k += ksnprintf(b + k, 1536 - (size_t)k, "SUBSYSTEM=power_supply") + 1;
    k += (int)ps_uevent_text(i, b + k, 1536 - (size_t)k - 64, 0);
    k += ksnprintf(b + k, 1536 - (size_t)k, "SEQNUM=%llu", (unsigned long long)++uevent_seq) + 1;
    if (k <= 1536)
        uevent_out(b, (size_t)k);
    kfree(b);
}

static void power_supplies(void)
{
    for (int i = 0; i < acpi_power_count() && i < 4; i++) {
        char d[128], p[192], t[192];
        ps_dir(i, d, sizeof d);
        mkdirs(d);
        ksnprintf(p, sizeof p, "%s/uevent", d);
        gen_file(p, gen_ps_uevent, i);
        char *a = kmalloc(1024);
        if (!a)
            return;
        long len = acpi_power_attrs(i, a, 1023);
        a[len < 0 ? 0 : len] = 0;
        int j = 0;
        for (char *l = a; *l && j < NPSATTR;) {
            int m = 0;
            while (l[m] && l[m] != '=' && m < 23)
                m++;
            memcpy(ps_attr[i][j], l, (size_t)m);
            ps_attr[i][j][m] = 0;
            ksnprintf(p, sizeof p, "%s/%s", d, ps_attr[i][j]);
            gen_file(p, gen_ps, i * NPSATTR + j);
            j++;
            while (*l && *l != '\n')
                l++;
            if (*l)
                l++;
        }
        kfree(a);
        mkdirs("class/power_supply");
        subsystem_link(d, "power_supply");
        ksnprintf(p, sizeof p, "class/power_supply/%s", acpi_power_name(i));
        ksnprintf(t, sizeof t, "../../%s", d);
        mklink(p, t);
    }
}

/* a PCI function's, as Linux's (drivers/pci/pci-driver.c's pci_uevent) */
static void pci_uevent(const char *action, const struct pci_dev *d)
{
    char b[512], v[160];
    int k = 0;
    uint32_t cls = pci_read32(d, 0x08) >> 8, sub = pci_read32(d, 0x2C);
    char dir[64];
    ksnprintf(dir, sizeof dir, "devices/pci0000:00/0000:%02x:%02x.%x", d->bus, d->dev, d->fn);
    ksnprintf(v, sizeof v, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=pci", 0, 0);
    ksnprintf(v, sizeof v, "PCI_CLASS=%X", cls);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    ksnprintf(v, sizeof v, "PCI_ID=%04X:%04X", d->vendor, d->device);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    ksnprintf(v, sizeof v, "PCI_SUBSYS_ID=%04X:%04X", sub & 0xFFFF, sub >> 16);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    ksnprintf(v, sizeof v, "PCI_SLOT_NAME=0000:%02x:%02x.%x", d->bus, d->dev, d->fn);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    ksnprintf(v, sizeof v, "MODALIAS=pci:v%08Xd%08Xsv%08Xsd%08Xbc%02Xsc%02Xi%02X", d->vendor, d->device,
              sub & 0xFFFF, sub >> 16, cls >> 16, cls >> 8 & 0xFF, cls & 0xFF);
    uev_add(b, sizeof b, &k, "%s", v, 0);
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

/* a uevent file: read, what gen makes (the device's own KEY=value lines);
   written with an action ("add", "change"...: Linux's synthetic uevent,
   kobject_synth_uevent), that event for the device, with those lines.
   The subsystem: the bus (pci, platform) or the class the device's
   directory is in (devices/virtual/net/eth0: net) */
static long uevent_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    char *t = kmalloc(1024);
    if (!t)
        return -ENOMEM;
    long len = ip->gen ? ip->gen(ip, t, 1023) : 0;
    if (len < 0)
        len = 0;
    if (len > 1023)
        len = 1023;
    t[len] = 0;
    if (!write) {
        long r = text_at(t, off, buf, n);
        kfree(t);
        return r;
    }
    char act[16];
    uint64_t k = 0;
    const char *in = buf;
    while (k < n && k < sizeof act - 1 && in[k] > ' ') {
        act[k] = in[k];
        k++;
    }
    act[k] = 0;
    static const char *const acts[] = { "add", "remove", "change", "move", "online", "offline", "bind", "unbind" };
    int ok = 0;
    for (unsigned i = 0; i < sizeof acts / sizeof *acts; i++)
        ok |= strcmp(act, acts[i]) == 0;
    if (!ok) {
        kfree(t);
        return -EINVAL;
    }
    const char *dir = ip->priv;         /* devices/.../NAME */
    char sub[32] = "";
    const char *last = 0, *prev = 0;
    for (const char *q = dir; *q; q++)
        if (*q == '/') {
            prev = last;
            last = q;
        }
    int in_sound = 0, in_video = 0;     /* (a class's directory on the way: devices/.../sound/cardN/...) */
    for (const char *q = dir; *q; q++)
        if (*q == '/') {
            in_sound |= strncmp(q, "/sound/card", 11) == 0;
            in_video |= strncmp(q, "/video4linux/", 13) == 0;
        }
    if (strncmp(dir, "devices/platform/", 17) == 0)
        memcpy(sub, "platform", 9);
    else if (strncmp(dir, "devices/virtual/block/", 22) == 0)
        memcpy(sub, "block", 6);        /* (a disk, or a partition under it) */
    else if (in_sound)
        memcpy(sub, "sound", 6);        /* (cardN, and its controlCN and pcm nodes under it) */
    else if (in_video)
        memcpy(sub, "video4linux", 12);
    else if (strncmp(dir, "devices/usb/", 12) == 0)
        memcpy(sub, "usb", 4);          /* (a device, or an interface under it) */
    else if (strncmp(dir, "devices/virtual/input/", 22) == 0)
        memcpy(sub, "input", 6);        /* (inputN, and its eventN under it) */
    else if (strncmp(dir, "devices/pci", 11) == 0 && prev && strncmp(prev + 1, "pci", 3) == 0)
        memcpy(sub, "pci", 4);           /* (a function: right under the host bridge) */
    else if (last && prev) {
        size_t m = (size_t)(last - prev - 1);
        if (m >= sizeof sub)
            m = sizeof sub - 1;
        memcpy(sub, prev + 1, m);
        sub[m] = 0;
    }
    char *b = kmalloc(2048), head[192];
    if (!b) {
        kfree(t);
        return -ENOMEM;
    }
    int o = 0;
    ksnprintf(head, sizeof head, "%s@/%s", act, dir);
    uev_add(b, 2048, &o, "%s", head, 0);
    uev_add(b, 2048, &o, "ACTION=%s", act, 0);
    uev_add(b, 2048, &o, "DEVPATH=/%s", dir, 0);
    if (sub[0])
        uev_add(b, 2048, &o, "SUBSYSTEM=%s", sub, 0);
    for (char *line = t; *line;) {      /* the file's own lines */
        char *e = line;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = 0;
        if (*line)
            uev_add(b, 2048, &o, "%s", line, 0);
        if (!c)
            break;
        line = e + 1;
    }
    uev_add(b, 2048, &o, "SYNTH_UUID=0", 0, 0);
    uev_add(b, 2048, &o, "SEQNUM=%llu", 0, ++uevent_seq);
    if (o <= 2048)
        uevent_out(b, (size_t)o);
    kfree(b);
    kfree(t);
    return (long)n;
}

void sysfs_drm_change(uint32_t minor, const char *slot)
{
    char dir[96], name[16];
    drm_paths(minor, slot, dir, name, sizeof dir);
    drm_uevent("change", minor, dir, 1);
}

void sysfs_drm_add(uint32_t minor, const char *slot)
{
    if (!sysroot)
        return;
    char dir[96], name[16], p[160], t[160];
    drm_paths(minor, slot, dir, name, sizeof dir);
    cred_kernel(1);
    mkdirs(dir);
    ksnprintf(p, sizeof p, "%s/dev", dir);
    gen_file(p, gen_drm, (int)(minor << 1));
    ksnprintf(p, sizeof p, "%s/uevent", dir);
    gen_file(p, gen_drm, (int)(minor << 1 | 1));
    ksnprintf(p, sizeof p, "%s/subsystem", dir);
    mklink(p, slot ? "../../../../../class/drm" : "../../../../class/drm");
    if (slot) {
        ksnprintf(p, sizeof p, "%s/device", dir);
        ksnprintf(t, sizeof t, "../../../%s", slot);
        mklink(p, t);
    }
    mkdirs("class/drm");
    ksnprintf(p, sizeof p, "class/drm/%s", name);
    ksnprintf(t, sizeof t, "../../%s", dir);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/char/226:%u", minor);
    mklink(p, t);
    cred_kernel(0);
    drm_uevent("add", minor, dir, 0);
}

void sysfs_drm_remove(uint32_t minor, const char *slot)
{
    if (!sysroot)
        return;
    char dir[96], name[16], p[160];
    drm_paths(minor, slot, dir, name, sizeof dir);
    cred_kernel(1);
    static const char *const files[] = { "dev", "uevent", "subsystem", "device" };
    for (unsigned k = 0; k < sizeof files / sizeof files[0]; k++) {
        ksnprintf(p, sizeof p, "%s/%s", dir, files[k]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    fs_rmdir(fs_ipath(sysroot), dir);
    if (slot) {
        ksnprintf(p, sizeof p, "devices/pci0000:00/%s/drm", slot);
        fs_rmdir(fs_ipath(sysroot), p);         /* (its other node may still be there: then it stays) */
    }
    ksnprintf(p, sizeof p, "class/drm/%s", name);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "dev/char/226:%u", minor);
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
    drm_uevent("remove", minor, dir, 0);
}

/* ---- input devices (dev/input.c): devices/virtual/input/inputN (name, phys, uniq, properties, the id files,
   the capabilities files, uevent: PRODUCT, NAME, EV, KEY...) and its eventN (dev, uevent: DEVNAME=input/eventN), each
   with subsystem -> class/input; class/input/{inputN,eventN}, dev/char/13:(64+N). What udev's input_id makes
   ID_INPUT_KEYBOARD and the like of, so libinput (Weston, Xorg) finds them. Values asked of input.c when read
   (arg: N << 5 | the attribute); made when a device registers, gone with it ---- */
#ifdef CONFIG_INPUT   /* unit-ifdef-ok: input.c's sysfs entries call into it (the INPUT unit) */
static long gen_input(struct inode *ip, char *buf, size_t n)
{
    long r = input_sysfs(ip->arg >> 5, ip->arg & 31, buf, n);
    return r < 0 ? 0 : r;
}

static const struct { const char *name; int what; } input_files[] = {
    { "name", INSYS_NAME }, { "phys", INSYS_PHYS }, { "uniq", INSYS_UNIQ }, { "uevent", INSYS_UEVENT },
    { "properties", INSYS_PROPERTIES }, { "capabilities/ev", INSYS_CAP_EV }, { "capabilities/key", INSYS_CAP_KEY },
    { "capabilities/rel", INSYS_CAP_REL }, { "capabilities/abs", INSYS_CAP_ABS }, { "capabilities/msc", INSYS_CAP_MSC },
    { "capabilities/led", INSYS_CAP_LED }, { "capabilities/sw", INSYS_CAP_SW }, { "id/bustype", INSYS_BUSTYPE },
    { "id/vendor", INSYS_VENDOR }, { "id/product", INSYS_PRODUCT }, { "id/version", INSYS_VERSION } };

static void input_uevent(const char *action, int num, int event)
{
    char t[1024], b[1536], head[128], dir[96];
    long len = input_sysfs(num, event ? INSYS_EV_UEVENT : INSYS_UEVENT, t, sizeof t - 1);
    if (len < 0)
        return;
    t[len] = 0;
    if (event)
        ksnprintf(dir, sizeof dir, "devices/virtual/input/input%d/event%d", num, num);
    else
        ksnprintf(dir, sizeof dir, "devices/virtual/input/input%d", num);
    int k = 0;
    ksnprintf(head, sizeof head, "%s@/%s", action, dir);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", dir, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=input", 0, 0);
    for (char *line = t; *line;) {
        char *e = line;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = 0;
        if (*line)
            uev_add(b, sizeof b, &k, "%s", line, 0);
        if (!c)
            break;
        line = e + 1;
    }
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

void sysfs_input_add(int num)
{
    if (!sysroot || !input_exists(num))
        return;
    char d[96], p[160], t[160];
    ksnprintf(d, sizeof d, "devices/virtual/input/input%d", num);
    cred_kernel(1);
    ksnprintf(p, sizeof p, "%s/capabilities", d);
    mkdirs(p);
    ksnprintf(p, sizeof p, "%s/id", d);
    mkdirs(p);
    ksnprintf(p, sizeof p, "%s/event%d", d, num);
    mkdirs(p);
    for (unsigned i = 0; i < sizeof input_files / sizeof input_files[0]; i++) {
        ksnprintf(p, sizeof p, "%s/%s", d, input_files[i].name);
        gen_file(p, gen_input, num << 5 | input_files[i].what);
    }
    ksnprintf(p, sizeof p, "%s/event%d/uevent", d, num);
    gen_file(p, gen_input, num << 5 | INSYS_EV_UEVENT);
    ksnprintf(p, sizeof p, "%s/event%d/dev", d, num);
    gen_file(p, gen_input, num << 5 | INSYS_EV_DEV);
    mkdirs("class/input");
    subsystem_link(d, "input");
    ksnprintf(p, sizeof p, "%s/event%d", d, num);
    subsystem_link(p, "input");
    ksnprintf(p, sizeof p, "%s/event%d/device", d, num);
    ksnprintf(t, sizeof t, "../../input%d", num);
    mklink(p, t);
    ksnprintf(p, sizeof p, "class/input/input%d", num);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
    ksnprintf(p, sizeof p, "class/input/event%d", num);
    ksnprintf(t, sizeof t, "../../%s/event%d", d, num);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/char/13:%d", 64 + num);
    mklink(p, t);
    cred_kernel(0);
    input_uevent("add", num, 0);
    input_uevent("add", num, 1);
}

void sysfs_input_remove(int num)
{
    if (!sysroot)
        return;
    input_uevent("remove", num, 1);
    input_uevent("remove", num, 0);
    char d[96], p[160];
    ksnprintf(d, sizeof d, "devices/virtual/input/input%d", num);
    cred_kernel(1);
    static const char *const ev[] = { "uevent", "dev", "subsystem", "device" };
    for (unsigned i = 0; i < sizeof ev / sizeof ev[0]; i++) {
        ksnprintf(p, sizeof p, "%s/event%d/%s", d, num, ev[i]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/event%d", d, num);
    fs_rmdir(fs_ipath(sysroot), p);
    for (unsigned i = 0; i < sizeof input_files / sizeof input_files[0]; i++) {
        ksnprintf(p, sizeof p, "%s/%s", d, input_files[i].name);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "%s/capabilities", d);
    fs_rmdir(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "%s/id", d);
    fs_rmdir(fs_ipath(sysroot), p);
    fs_rmdir(fs_ipath(sysroot), d);
    ksnprintf(p, sizeof p, "class/input/input%d", num);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "class/input/event%d", num);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "dev/char/13:%d", 64 + num);
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
}
#endif

/* ---- USB devices (dev/usbfs.c: served by rumpusb): devices/usb/NAME
   (NAME as Linux's: BUS-PORT), listed in bus/usb/devices, each with what
   libusb's Linux backend reads (busnum, devnum, speed, bConfigurationValue
   and the binary descriptors) and dev and uevent (DEVNAME bus/usb/BBB/DDD);
   their values asked of usbfs.c when read (arg: its index << 4 | which) */
static const char *const usb_attrs[] = {
    "dev", "uevent", "busnum", "devnum", "speed", "bConfigurationValue", "descriptors",
    "idVendor", "idProduct", "bcdDevice", "bNumConfigurations", "bDeviceClass", "devpath",
    "manufacturer", "product", "serial",        /* (only the ones it has) */
};
#define NUSBATTR (sizeof usb_attrs / sizeof usb_attrs[0])

static long gen_usb(struct inode *ip, char *buf, size_t n)
{
    return usbfs_sysfs_attr(ip->arg >> 4, ip->arg & 15, buf, n);
}

static void usb_uevent(const char *action, int idx, const char *name)
{
    char b[640], t[400], head[96];
    int k = 0;
    long len = usbfs_sysfs_attr(idx, 1, t, sizeof t - 1);
    t[len > 0 ? len : 0] = 0;
    ksnprintf(head, sizeof head, "%s@/devices/usb/%s", action, name);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/devices/usb/%s", name, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=usb", 0, 0);
    for (char *line = t; *line;) {      /* the uevent file's lines */
        char *e = line;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = 0;
        if (*line)
            uev_add(b, sizeof b, &k, "%s", line, 0);
        if (!c)
            break;
        line = e + 1;
    }
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

void sysfs_usb_add(int idx, const char *name, uint32_t rdev)
{
    if (!sysroot)
        return;
    char d[96], p[160], t[160];
    ksnprintf(d, sizeof d, "devices/usb/%s", name);
    cred_kernel(1);
    mkdirs(d);
    for (unsigned a = 0; a < NUSBATTR; a++) {
        ksnprintf(p, sizeof p, "%s/%s", d, usb_attrs[a]);
        if (a < 13 || usbfs_sysfs_attr(idx, (int)a, t, sizeof t) > 0)
            gen_file(p, gen_usb, idx << 4 | (int)a);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    mklink(p, "../../../bus/usb");
    ksnprintf(p, sizeof p, "bus/usb/devices/%s", name);
    ksnprintf(t, sizeof t, "../../../%s", d);
    mklink(p, t);
    ksnprintf(p, sizeof p, "dev/char/%u:%u", rdev >> 8, rdev & 0xFF);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
    cred_kernel(0);
    usb_uevent("add", idx, name);
}

/* (before usbfs.c lets the device go: its uevent's values are asked) */
void sysfs_usb_remove(int idx, const char *name, uint32_t rdev)
{
    if (!sysroot)
        return;
    usb_uevent("remove", idx, name);
    char d[96], p[160];
    ksnprintf(d, sizeof d, "devices/usb/%s", name);
    cred_kernel(1);
    for (unsigned a = 0; a < NUSBATTR; a++) {
        ksnprintf(p, sizeof p, "%s/%s", d, usb_attrs[a]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    fs_unlink(fs_ipath(sysroot), p);
    fs_rmdir(fs_ipath(sysroot), d);
    ksnprintf(p, sizeof p, "bus/usb/devices/%s", name);
    fs_unlink(fs_ipath(sysroot), p);
    ksnprintf(p, sizeof p, "dev/char/%u:%u", rdev >> 8, rdev & 0xFF);
    fs_unlink(fs_ipath(sysroot), p);
    cred_kernel(0);
}

/* an interface's directory, devices/usb/NAME/NAME:C.I, made when a driver
   puts a class device under it (dev/dri.c: DRIHOST_USBDEVICE): what
   udev's usb_id reads (its class numbers; the device's above it) */
static const char *const usb_if_attrs[] = {
    "uevent", "bInterfaceNumber", "bAlternateSetting", "bInterfaceClass", "bInterfaceSubClass",
    "bInterfaceProtocol", "bNumEndpoints",
};
#define NUSBIFATTR (sizeof usb_if_attrs / sizeof usb_if_attrs[0])

static long gen_usb_if(struct inode *ip, char *buf, size_t n)
{
    return usbfs_sysfs_if_attr(ip->arg >> 12, ip->arg >> 4 & 0xFF, ip->arg & 15, buf, n);
}

static void usbif_dir(char *d, size_t n, const struct sysfs_usbif *u)
{
    ksnprintf(d, n, "devices/usb/%s/%s:%d.%d", u->name, u->name, u->config, u->ifno);
}

static void usbif_uevent(const char *action, const struct sysfs_usbif *u, const char *d)
{
    char b[512], t[256], head[96];
    int k = 0;
    long len = usbfs_sysfs_if_attr(u->idx, u->ifno, 0, t, sizeof t - 1);
    t[len > 0 ? len : 0] = 0;
    ksnprintf(head, sizeof head, "%s@/%s", action, d);
    uev_add(b, sizeof b, &k, "%s", head, 0);
    uev_add(b, sizeof b, &k, "ACTION=%s", action, 0);
    uev_add(b, sizeof b, &k, "DEVPATH=/%s", d, 0);
    uev_add(b, sizeof b, &k, "SUBSYSTEM=usb", 0, 0);
    for (char *line = t; *line;) {
        char *e = line;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = 0;
        if (*line)
            uev_add(b, sizeof b, &k, "%s", line, 0);
        if (!c)
            break;
        line = e + 1;
    }
    uev_add(b, sizeof b, &k, "SEQNUM=%llu", 0, ++uevent_seq);
    if (k <= (int)sizeof b)
        uevent_out(b, (size_t)k);
}

/* (called under cred_kernel(1); d: room for the directory's path) */
static void usbif_add(const struct sysfs_usbif *u, char *d, size_t n)
{
    char p[192], t[96];
    struct inode *ip;
    usbif_dir(d, n, u);
    if (fs_lookup(fs_ipath(sysroot), d, &ip) == 0)
        return;                         /* (there: another class device's) */
    mkdirs(d);
    for (unsigned a = 0; a < NUSBIFATTR; a++) {
        ksnprintf(p, sizeof p, "%s/%s", d, usb_if_attrs[a]);
        gen_file(p, gen_usb_if, u->idx << 12 | (u->ifno & 0xFF) << 4 | (int)a);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    up_to(t, sizeof t, d, "bus/usb");
    mklink(p, t);
    cred_kernel(0);
    usbif_uevent("add", u, d);
    cred_kernel(1);
}

/* (once its class device is gone: the directory left if another is in it) */
static void usbif_remove(const struct sysfs_usbif *u)
{
    char d[96], p[192];
    struct inode *ip;
    usbif_dir(d, sizeof d, u);
    cred_kernel(1);
    static const char *const cls[] = { "sound", "video4linux" };
    for (unsigned i = 0; i < 2; i++) {
        ksnprintf(p, sizeof p, "%s/%s", d, cls[i]);
        if (fs_lookup(fs_ipath(sysroot), p, &ip) == 0) {
            cred_kernel(0);
            return;
        }
    }
    cred_kernel(0);
    usbif_uevent("remove", u, d);
    cred_kernel(1);
    for (unsigned a = 0; a < NUSBIFATTR; a++) {
        ksnprintf(p, sizeof p, "%s/%s", d, usb_if_attrs[a]);
        fs_unlink(fs_ipath(sysroot), p);
    }
    ksnprintf(p, sizeof p, "%s/subsystem", d);
    fs_unlink(fs_ipath(sysroot), p);
    fs_rmdir(fs_ipath(sysroot), d);
    cred_kernel(0);
}

/* node0/meminfo: the node is all the memory there is */
static long gen_node_meminfo(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    uint64_t total = frames_total() * 4, free_kb = frames_free() * 4;
    int k = ksnprintf(buf, n, "Node 0 MemTotal:       %8llu kB\nNode 0 MemFree:        %8llu kB\n"
                      "Node 0 MemUsed:        %8llu kB\n", total, free_kb, total - free_kb);
    return k < (int)n ? k : (long)n;
}

/* the screen's modes, Linux's way ("U:1920x1080p-0" a line): the ones
   the firmware offers (UEFI), else the one there is */
static long gen_modes(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    size_t k = 0;
    if (!boot.nmodes)
        return ksnprintf(buf, n, "U:%ux%up-0\n", boot.fb_width, boot.fb_height);
    for (int i = 0; i < boot.nmodes && k + 32 < n; i++)
        k += (size_t)ksnprintf(buf + k, n - k, "U:%ux%up-0\n", boot.modes[i].width, boot.modes[i].height);
    return (long)k;
}

/* the monitor's EDID as the firmware read it (Linux's /sys/firmware/edid) */
static long gen_edid(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    size_t k = boot.edid_len < n ? boot.edid_len : n;
    memcpy(buf, boot.edid, k);
    return (long)k;
}

void sysfs_init(void)
{
    sysroot = mount_sysroot();
    cred_kernel(1);
    if (pstore_old_len()) {             /* the run before's log (ticket 0148), where Linux's pstore has it */
        struct inode *ip = 0;
        mkdirs("fs/pstore");
        if (fs_create(fs_ipath(sysroot), "fs/pstore/console-ramoops-0", S_IFREG | 0400, &ip) >= 0 || ip) {
            ip->rw = pstore_old_rw;
            ip->size = pstore_old_len();
        }
    }
    static const char *const dirs[] = {
        "block", "bus", "class", "dev/block", "dev/char", "devices/system/cpu/cpu0",
        "firmware", "fs/cgroup", "kernel", "module", "power",
    };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++)
        mkdirs(dirs[i]);
    /* the CPUs online are 0..ncpu-1 */
    char list[16];
    ksnprintf(list, sizeof list, ncpu > 1 ? "0-%d" : "0", ncpu - 1);
    text("devices/system/cpu/online", "%s\n", list);
    text("devices/system/cpu/possible", "%s\n", list);
    text("devices/system/cpu/present", "%s\n", list);
    text("devices/system/cpu/kernel_max", "%d\n", MAXCPU - 1);
    /* the CPU's speculative-execution flaws, as Linux names them (lscpu,
       spectre-meltdown-checker): what applies, told as it is; what is
       mitigated says how (cpu_vulnerability; 0163) */
    static const char *const vulns[] = { "meltdown", "spectre_v1", "spectre_v2", "spec_store_bypass", "l1tf", "mds" };
    mkdirs("devices/system/cpu/vulnerabilities");
    char said[96];
    int ns = 0;
    said[0] = 0;
    for (unsigned i = 0; i < sizeof vulns / sizeof vulns[0]; i++) {
        const char *v = cpu_vulnerability(vulns[i]);
        if (v) {
            char vp[64];
            ksnprintf(vp, sizeof vp, "devices/system/cpu/vulnerabilities/%s", vulns[i]);
            text(vp, "%s\n", v);
            if (!strncmp(v, "Vulnerable", 10))
                ns += ksnprintf(said + ns, sizeof said - (size_t)ns, " %s", vulns[i]);
        }
    }
    if (said[0])
        kprintf("rainyday: CPU flaws not mitigated:%s (/sys/devices/system/cpu/vulnerabilities)\n", said);
    for (int c = 1; c < ncpu; c++) {
        char d[48], l[48];
        ksnprintf(d, sizeof d, "devices/system/cpu/cpu%d", c);
        mkdirs(d);
        ksnprintf(l, sizeof l, "devices/system/cpu/cpu%d/node0", c);
        mklink(l, "../../node/node0");
    }
    /* one NUMA node, holding the CPU and all the memory */
    mkdirs("devices/system/node/node0");
    text("devices/system/node/online", "0\n");
    text("devices/system/node/possible", "0\n");
    text("devices/system/node/has_cpu", "0\n");
    text("devices/system/node/has_memory", "0\n");
    text("devices/system/node/has_normal_memory", "0\n");
    text("devices/system/node/node0/cpulist", "%s\n", list);
    text("devices/system/node/node0/cpumap", "%lx\n", ncpu >= 64 ? ~0UL : (1UL << ncpu) - 1);
    text("devices/system/node/node0/distance", "10\n");
    gen_file("devices/system/node/node0/meminfo", gen_node_meminfo, 0);
    mklink("devices/system/cpu/cpu0/node0", "../../node/node0");
    pci_functions();
    text("kernel/uevent_helper", "\n");
    mkdirs("kernel/mm/transparent_hugepage");
    rw_file("kernel/mm/transparent_hugepage/enabled", 0644, thp_rw, 0);
    if (SWAP) {                         /* (Linux's zswap: the pool in front of a swap disk) */
        static const char *const zs[ZS_N] = { "enabled", "max_pool_percent", "accept_threshold_percent",
                                              "compressor" };
        mkdirs("module/zswap/parameters");
        for (int i = 0; i < ZS_N; i++) {
            char p[64];
            ksnprintf(p, sizeof p, "module/zswap/parameters/%s", zs[i]);
            rw_file(p, 0644, zswap_file, i);
        }
    }
    rw_file("kernel/mm/transparent_hugepage/defrag", 0644, thp_rw, 1);
    text("kernel/mm/transparent_hugepage/hpage_pmd_size", "%lu\n", HUGE_SIZE);
    rw_file("power/state", 0644, power_state, 0);
    rw_file("power/mem_sleep", 0644, power_mem_sleep, 0);
    rw_file("power/resume", 0644, power_resume, 0);
    rw_file("power/resume_offset", 0644, power_resume_offset, 0);
    rw_file("power/pm_freeze_timeout", 0644, power_timeout, 0);
    acpi_tables();
    dmi_files();
    efi_files();

    /* character devices, by class */
    device("mem", "null", 0, DEV_NULL, 0);
    device("mem", "zero", 0, DEV_ZERO, 0);
    device("mem", "full", 0, DEV_FULL, 0);
    device("mem", "random", 0, DEV_RANDOM, 0);
    device("mem", "kmsg", 0, DEV_KMSG, 0);
    device("mem", "urandom", 0, DEV_URANDOM, 0);
    device("tty", "tty", 0, DEV_TTY, 0);
    device("tty", "console", 0, DEV_CONSOLE, 0);
    device("tty", "ptmx", 0, DEV_PTMX, 0);
    device("misc", "autofs", 0, DEV_AUTOFS, 0);  /* (systemd's sign of autofs: /sys/class/misc/autofs) */
    device("misc", "fuse", 0, DEV_FUSE, 0);
    device("misc", "uinput", 0, DEV_UINPUT, 0);
    device("misc", "tun", 0, DEV_TUN, 0);
    for (int n = 0; n <= NCONS; n++) {  /* the consoles */
        char name[8];
        ksnprintf(name, sizeof name, "tty%d", n);
        device("tty", name, 0, DEV(4, n), 0);
    }
    /* console/active: the kernel's consoles, as Linux without console=:
       tty0 (the serial ports show the VT consoles here, not consoles of
       their own: systemd's getty generator adds no serial getty) */
    gen_file("devices/virtual/tty/console/active", gen_console_active, 0);
    struct inode *act = gen_file("devices/virtual/tty/tty0/active", gen_active, 0);
    if (act)
        act->changes = &vt_changes;     /* (a switch is told: logind polls it, as sysfs_notify) */
    for (int k = 0; k < NSERIAL; k++)   /* the serial ports, and the console each is on */
        if (console_serial_present(k)) {
            char name[8], path[64];
            ksnprintf(name, sizeof name, "ttyS%d", k);
            device("tty", name, 0, DEV(4, 64 + k), 0);
            ksnprintf(path, sizeof path, "devices/virtual/tty/%s/rainyday_console", name);
            rw_file(path, 0644, serial_console, k);
        }
    power_supplies();
    device("rtc", "rtc0", 0, DEV_RTC, 0);
    text("devices/virtual/rtc/rtc0/name", "rtc_cmos\n");
    gen_file("devices/virtual/rtc/rtc0/date", gen_rtc, 0);
    gen_file("devices/virtual/rtc/rtc0/time", gen_rtc, 1);
    gen_file("devices/virtual/rtc/rtc0/since_epoch", gen_rtc, 2);
    rw_file("devices/virtual/rtc/rtc0/wakealarm", 0644, rtc_alarm_file, 0);
    mkdirs("devices/virtual/rtc/rtc0/device/power");
    text("devices/virtual/rtc/rtc0/device/power/wakeup", "%s\n", pm_can_suspend() ? "enabled" : "disabled");

    if (boot.edid_len)
        gen_file("firmware/edid", gen_edid, 0);
    /* the screen the loader set up (Linux's fbdev files: Xorg's fbdev
       driver and fbset read them; the mode is the loader's, fixed) */
    if (fb_present()) {
#define FB0 "devices/platform/simple-framebuffer.0/graphics/fb0"
        platform_device("simple-framebuffer");
        device_in("devices/platform/simple-framebuffer.0", "graphics", "fb0", 0, DEV_FB0, 0);
        mklink(FB0 "/device", "../../../simple-framebuffer.0");
        mklink(FB0 "/subsystem", "../../../../../class/graphics");
        text(FB0 "/name", "rainydayfb\n");
        text(FB0 "/virtual_size", "%u,%u\n", boot.fb_width, boot.fb_height);
        text(FB0 "/bits_per_pixel", "%u\n", (unsigned)boot.fb_bpp);
        text(FB0 "/stride", "%u\n", boot.fb_pitch);
        gen_file(FB0 "/modes", gen_modes, 0);
        text(FB0 "/mode", "U:%ux%up-0\n", boot.fb_width, boot.fb_height);
#undef FB0
    }

    struct blkdev *d;
    for (int i = 0; (d = blk_nth(i)) != 0; i++)
        if (d->rw)
            block_device(d);

    net_if("lo", LO_INDEX, 0);
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used)
            net_if(netdevs[i].name, netdevs[i].index, netdevs[i].slot);
    cred_kernel(0);
#ifdef CONFIG_INPUT   /* unit-ifdef-ok: the same, its registration */
    for (int i = 0; i < 32; i++)        /* (the input devices made before: the PS/2 keyboard and mouse) */
        sysfs_input_add(i);
#endif
}
