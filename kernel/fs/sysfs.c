/* Gibux: sysfs, /sys. The devices there are, as Linux lays them out:
   each under /sys/devices/virtual/<class>/<name> with its "dev" and
   "uevent" (what mdev -s reads to make /dev), and links to it from
   /sys/class/<class>, /sys/block and /sys/dev/{block,char}/MAJ:MIN; the
   network interfaces with their address, MTU, state and counters; the
   disk's size; the one CPU; the PCI functions (/sys/bus/pci/devices, what
   lspci reads: ids, class, and the driver that took each). Read-only;
   values that change are made when read. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../mm.h"
#include "../cred.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../errno.h"
#include "../dev/blk.h"
#include "../dev/pci.h"
#include "../net/net.h"
#include "asm/rtc.h"
#include "asm/smp.h"

/* fixed text, made at boot: ip->arg indexes it */
#define NTEXT 256
static char *texts[NTEXT];
static int ntexts;

static long gen_text(struct inode *ip, char *buf, size_t n)
{
    const char *t = ip->arg >= 0 && ip->arg < ntexts ? texts[ip->arg] : "";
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

static void gen_file(const char *path, long (*gen)(struct inode *, char *, size_t), int arg)
{
    struct inode *ip;
    if (fs_create(fs_ipath(sysroot), path, S_IFREG | 0444, &ip) < 0 && !ip)
        return;
    ip->gen = gen;
    ip->arg = arg;
}

static void text(const char *path, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void text(const char *path, const char *fmt, ...)
{
    if (ntexts >= NTEXT)
        return;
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
    texts[ntexts] = t;
    gen_file(path, gen_text, ntexts++);
}

static void mklink(const char *path, const char *target)
{
    fs_symlink(fs_ipath(sysroot), path, target);
}

/* a device: /sys/devices/virtual/CLASS/NAME, with dev and uevent, and
   its links */
static void device(const char *class, const char *name, int block, uint32_t rdev,
                   const char *devtype)
{
    char d[128], p[160], t[160];
    ksnprintf(d, sizeof d, "devices/virtual/%s/%s", class, name);
    mkdirs(d);
    ksnprintf(p, sizeof p, "%s/dev", d);
    text(p, "%u:%u\n", rdev >> 8, rdev & 0xFF);
    ksnprintf(p, sizeof p, "%s/uevent", d);
    text(p, "MAJOR=%u\nMINOR=%u\nDEVNAME=%s\n%s%s%s", rdev >> 8, rdev & 0xFF, name,
         devtype ? "DEVTYPE=" : "", devtype ? devtype : "", devtype ? "\n" : "");
    ksnprintf(p, sizeof p, "class/%s", class);
    mkdirs(p);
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

/* ---- values made when read ---- */

#define NET_LO 0
/* (an Ethernet interface: arg is its ifindex) */
static struct netdev *nd(struct inode *ip) { return netdev_by_index((int)ip->arg); }

static long put(char *buf, size_t n, const char *fmt, uint64_t v)
{
    int k = ksnprintf(buf, n, fmt, v);
    return k < (int)n ? k : (long)n;
}

static long gen_operstate(struct inode *ip, char *buf, size_t n)
{
    int up = ip->arg == NET_LO ? netif.lo_up : nd(ip) && nd(ip)->up;
    int k = ksnprintf(buf, n, "%s", !up ? "down\n" : ip->arg == NET_LO ? "unknown\n" : "up\n");
    return k < (int)n ? k : (long)n;
}

static long gen_carrier(struct inode *ip, char *buf, size_t n)
{
    return put(buf, n, "%lu\n", (uint64_t)((ip->arg == NET_LO ? netif.lo_up : nd(ip) && nd(ip)->up) != 0));
}

static long gen_flags(struct inode *ip, char *buf, size_t n)
{
    uint64_t f = ip->arg == NET_LO ? 0x8 | (netif.lo_up ? 1 : 0) : 0x1002 | (nd(ip) && nd(ip)->up ? 1 : 0);
    return put(buf, n, "0x%lx\n", f);
}

/* statistics: arg = ifindex * 4 + which (rx_bytes, tx_bytes, rx_packets, tx_packets) */
static long gen_stat(struct inode *ip, char *buf, size_t n)
{
    uint64_t v = 0;
    struct netdev *d = ip->arg / 4 == NET_LO ? 0 : netdev_by_index((int)(ip->arg / 4));
    if (d) {
        uint64_t all[4] = { d->rx_bytes, d->tx_bytes, d->rx_packets, d->tx_packets };
        v = all[ip->arg % 4];
    }
    return put(buf, n, "%lu\n", v);
}

/* a block device's size in sectors, whether it is read-only (arg: its
   number) */
static long gen_disk_size(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg);
    return put(buf, n, "%lu\n", d ? d->sectors : 0);
}

static long gen_disk_ro(struct inode *ip, char *buf, size_t n)
{
    struct blkdev *d = blk_find((uint32_t)ip->arg);
    return put(buf, n, "%lu\n", (uint64_t)(d && d->readonly));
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

static void block_device(struct blkdev *d)
{
    char p[128];
    device("block", d->name, 1, d->rdev, d->partno ? "partition" : "disk");
    ksnprintf(p, sizeof p, "devices/virtual/block/%s/size", d->name);
    gen_file(p, gen_disk_size, d->rdev);
    ksnprintf(p, sizeof p, "devices/virtual/block/%s/ro", d->name);
    gen_file(p, gen_disk_ro, d->rdev);
    if ((d->rdev >> 8) == LOOP_MAJOR) {
        ksnprintf(p, sizeof p, "devices/virtual/block/%s/loop", d->name);
        mkdirs(p);
        ksnprintf(p, sizeof p, "devices/virtual/block/%s/loop/backing_file", d->name);
        gen_file(p, gen_loop_file, d->rdev);
    }
    if (d->partno) {
        ksnprintf(p, sizeof p, "devices/virtual/block/%s/partition", d->name);
        text(p, "%d\n", d->partno);
        ksnprintf(p, sizeof p, "devices/virtual/block/%s/start", d->name);
        text(p, "%llu\n", d->start);
        return;
    }
    ksnprintf(p, sizeof p, "devices/virtual/block/%s/removable", d->name);
    text(p, "0\n");
    static const char *const q[] = { "logical_block_size", "physical_block_size", "hw_sector_size" };
    ksnprintf(p, sizeof p, "devices/virtual/block/%s/queue", d->name);
    mkdirs(p);
    for (unsigned i = 0; i < 3; i++) {
        ksnprintf(p, sizeof p, "devices/virtual/block/%s/queue/%s", d->name, q[i]);
        text(p, "512\n");
    }
    ksnprintf(p, sizeof p, "devices/virtual/block/%s/queue/rotational", d->name);
    text(p, "0\n");
}

static long gen_rtc(struct inode *ip, char *buf, size_t n)
{
    int t[6];
    rtc_get(t);
    if (ip->arg == 0)
        return ksnprintf(buf, n, "%04d-%02d-%02d\n", t[0], t[1], t[2]);
    if (ip->arg == 1)
        return ksnprintf(buf, n, "%02d:%02d:%02d\n", t[3], t[4], t[5]);
    return put(buf, n, "%lu\n", rtc_epoch());
}

static void net_if(const char *name, int which, int index, const uint8_t *mac)
{
    char d[96], p[160];
    ksnprintf(d, sizeof d, "devices/virtual/net/%s", name);
    mkdirs(d);
    ksnprintf(p, sizeof p, "%s/statistics", d);
    mkdirs(p);
    ksnprintf(p, sizeof p, "%s/address", d);
    text(p, "%02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ksnprintf(p, sizeof p, "%s/broadcast", d);
    text(p, "%s\n", which == NET_LO ? "00:00:00:00:00:00" : "ff:ff:ff:ff:ff:ff");
    ksnprintf(p, sizeof p, "%s/mtu", d);
    text(p, "%d\n", which == NET_LO ? 65536 : ETH_MTU);
    ksnprintf(p, sizeof p, "%s/ifindex", d);
    text(p, "%d\n", index);
    ksnprintf(p, sizeof p, "%s/iflink", d);
    text(p, "%d\n", index);
    ksnprintf(p, sizeof p, "%s/type", d);
    text(p, "%d\n", which == NET_LO ? 772 : 1);
    ksnprintf(p, sizeof p, "%s/addr_len", d);
    text(p, "6\n");
    ksnprintf(p, sizeof p, "%s/tx_queue_len", d);
    text(p, "1000\n");
    ksnprintf(p, sizeof p, "%s/uevent", d);
    text(p, "INTERFACE=%s\nIFINDEX=%d\n", name, index);
    ksnprintf(p, sizeof p, "%s/operstate", d);
    gen_file(p, gen_operstate, which);
    ksnprintf(p, sizeof p, "%s/carrier", d);
    gen_file(p, gen_carrier, which);
    ksnprintf(p, sizeof p, "%s/flags", d);
    gen_file(p, gen_flags, which);
    static const char *const stats[4] = { "rx_bytes", "tx_bytes", "rx_packets", "tx_packets" };
    for (int k = 0; k < 4; k++) {
        ksnprintf(p, sizeof p, "%s/statistics/%s", d, stats[k]);
        gen_file(p, gen_stat, which * 4 + k);
    }
    mkdirs("class/net");
    char t[128];
    ksnprintf(p, sizeof p, "class/net/%s", name);
    ksnprintf(t, sizeof t, "../../%s", d);
    mklink(p, t);
}

/* a PCI function's files: arg = its place in bus order (pci_nth) * 8 + which */
enum { PCI_UEVENT, PCI_VENDOR, PCI_DEVICE, PCI_CLASS_FILE, PCI_SUBVENDOR, PCI_SUBDEVICE, PCI_FILES };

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
    }
    return k < (int)n ? k : (long)n;
}

static void pci_functions(void)
{
    static const char *const files[PCI_FILES] = { "uevent", "vendor", "device", "class", "subsystem_vendor",
                                                  "subsystem_device" };
    struct pci_dev d;
    mkdirs("bus/pci/devices");
    for (int i = 0; i < 512 && pci_nth(i, &d) == 0; i++) {
        char slot[16], dir[64], p[96], t[96];
        ksnprintf(slot, sizeof slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
        ksnprintf(dir, sizeof dir, "devices/pci0000:00/%s", slot);
        mkdirs(dir);
        for (int k = 0; k < PCI_FILES; k++) {
            ksnprintf(p, sizeof p, "%s/%s", dir, files[k]);
            gen_file(p, gen_pci, i * 8 + k);
        }
        ksnprintf(p, sizeof p, "bus/pci/devices/%s", slot);
        ksnprintf(t, sizeof t, "../../../%s", dir);
        mklink(p, t);
    }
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

void sysfs_init(void)
{
    sysroot = mount_sysroot();
    cred_kernel(1);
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
    text("power/state", "\n");

    /* character devices, by class */
    device("mem", "null", 0, DEV_NULL, 0);
    device("mem", "zero", 0, DEV_ZERO, 0);
    device("mem", "random", 0, DEV_RANDOM, 0);
    device("mem", "urandom", 0, DEV_URANDOM, 0);
    device("tty", "tty", 0, DEV_TTY, 0);
    device("tty", "console", 0, DEV_CONSOLE, 0);
    device("tty", "ptmx", 0, DEV_PTMX, 0);
    device("tty", "ttyS0", 0, DEV_TTYS0, 0);
    device("rtc", "rtc0", 0, DEV_RTC, 0);
    text("devices/virtual/rtc/rtc0/name", "rtc_cmos\n");
    gen_file("devices/virtual/rtc/rtc0/date", gen_rtc, 0);
    gen_file("devices/virtual/rtc/rtc0/time", gen_rtc, 1);
    gen_file("devices/virtual/rtc/rtc0/since_epoch", gen_rtc, 2);

    struct blkdev *d;
    for (int i = 0; (d = blk_nth(i)) != 0; i++)
        if (d->rw)
            block_device(d);

    static const uint8_t none[6];
    net_if("lo", NET_LO, 1, none);
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdevs[i].used)
            net_if(netdevs[i].name, netdevs[i].index, netdevs[i].index, netdevs[i].mac);
    cred_kernel(0);
}
