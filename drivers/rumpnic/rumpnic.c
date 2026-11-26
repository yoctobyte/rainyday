/* rumpnic: a PCI network card driven by NetBSD's own driver for it (wm:
   Intel 8254x/8257x/82580/I21x; igc: Intel I225/I226; re: RealTek
   8139C+/8169/8168/8111/8101; rge: RealTek 8125/8126; pcn: AMD PCnet), in
   a rump kernel, as a process over the device gate. The card's frames reach Rainyday through a
   TAP interface: in the rump kernel, the card's interface (wm0) and a
   virt0 are members of one bridge, and virt0 is a TAP that rump's virtif
   makes through Rainyday's /dev/net/tun (tun0 there, which rumpnic renames:
   eth0, eth1, ... as Rainyday's own drivers name theirs). Rainyday then uses
   that interface like any other: DHCP, addresses, routes.
     rumpnic [-v] [-w] [-n NAME] [-u USER] [GROUP]
   GROUP: /dev/vfio/N or noiommu-N; default: the first network card there.
   -n NAME: the interface's name in Rainyday (default eth%d: the lowest free).
   -w: run under init's respawn: with no card free, wait for ever instead
   of exiting; so too with a card NetBSD has no driver for (held, so the
   next one started takes the next card); after another failure, wait
   5 s before exiting.
   -u USER: once the card is bridged, run as USER (a name, or UID[:GID]),
   confined (lib/confine.c): an empty read-only root in a mount namespace
   of its own (this thread's: the rump kernel's threads, started before,
   keep the old view, behind the filter), no new privileges, and a
   seccomp filter of the calls a rump kernel makes (anything else: EPERM):
     I/O on what it holds    read write readv writev close lseek pread64
                             pwrite64 ioctl (vfio, the TAP) poll ppoll
     memory                  mmap munmap mprotect madvise brk
     threads                 futex clone clone3 set_robust_list rseq
                             sched_yield sched_getaffinity
     time, signals           pause nanosleep clock_nanosleep clock_gettime
                             clock_getres gettimeofday rt_sigaction
                             rt_sigprocmask rt_sigreturn restart_syscall
                             getpid gettid tgkill (its own threads only)
     the rest                getrandom fstat newfstatat exit exit_group

   The host side of rump is ours here, as far as the card needs it: its
   PCI hypercalls (rumpcomp_pci_*: configuration space, BARs, interrupts,
   DMA memory) over vfiodev, and the rump kernel's memory (rumpuser_malloc
   and friends): rump's drivers give the card the bus address of any
   kernel memory (an mbuf's), so all of it is the gate's DMA memory. The
   rest of rumpuser is NetBSD's librumpuser. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/mman.h>
#include <signal.h>
#include <execinfo.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>   /* (the host types rump_syscalls.h names) */
#include <rump/rump.h>
#include <rump/rump_syscalls.h>
#include <rump/rumpuser_component.h>
#include "../lib/vfiodev.h"
#include "../lib/confine.h"
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>

static struct vfiodev *gate;
static int wait_mode;              /* -w: under init's respawn */
static int verbose;

/* ---- the rump kernel's memory: the gate's DMA memory ---- */

#define DMA_MAX (2u << 20)              /* (vfiodev's largest piece) */

int rumpuser_malloc(size_t howmuch, int alignment, void **memp)
{
    size_t align = alignment ? (size_t)alignment : sizeof(void *);
    void *p = howmuch <= DMA_MAX && align <= DMA_MAX ? vfiodev_dma_alloc(gate, howmuch, align, 0, 0) : 0;
    if (!p) {
        fprintf(stderr, "rumpnic: no DMA memory for %zu bytes (aligned %zu)\n", howmuch, align);
        return ENOMEM;
    }
    *memp = p;
    return 0;
}

void rumpuser_free(void *ptr, size_t size)
{
    vfiodev_dma_free(gate, ptr, size);
}

int rumpuser_anonmmap(void *prefaddr, size_t size, int alignbit, int exec, void **memp)
{
    (void)alignbit;                     /* (as librumpuser on a host without MAP_ALIGNED) */
    void *m = mmap(prefaddr, size, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0),
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED)
        return errno;
    *memp = m;
    return 0;
}

void rumpuser_unmap(void *addr, size_t len)
{
    munmap(addr, len);
}

/* ---- PCI: the one gated card, as bus 0, device 0, function 0 ---- */

struct rumpcomp_pci_dmaseg {
    unsigned long ds_pa, ds_len, ds_vacookie;
};

static int ours(unsigned bus, unsigned dev, unsigned fun) { return bus == 0 && dev == 0 && fun == 0; }

int rumpcomp_pci_confread(unsigned bus, unsigned dev, unsigned fun, int reg, unsigned int *v)
{
    *v = ours(bus, dev, fun) ? vfiodev_cfg_read32(gate, reg) : 0xFFFFFFFFu;
    return 0;
}

int rumpcomp_pci_confwrite(unsigned bus, unsigned dev, unsigned fun, int reg, unsigned int v)
{
    if (ours(bus, dev, fun))
        vfiodev_cfg_write32(gate, reg, v);
    return 0;
}

/* a BAR, by the address the driver read from it */
void *rumpcomp_pci_map(unsigned long addr, unsigned long len)
{
    uint64_t off, size;
    int n = vfiodev_bar_of(gate, addr, &off);
    volatile uint8_t *b = n < 0 ? 0 : vfiodev_bar(gate, n, &size);
    if (!b || off > size || len > size - off) {     /* (no wrap: 0038) */
        fprintf(stderr, "rumpnic: no BAR at %#lx (%lu bytes): BAR %d, offset %#lx, size %#lx\n", addr, len,
                n, (unsigned long)(n < 0 ? 0 : off), (unsigned long)(b ? size : 0));
        return 0;
    }
    return (void *)(b + off);
}

/* NetBSD's paravirt_membar_sync (a full barrier against a hypervisor's
   view, for virtio's rings): its arch code, which rump has none of */
void rumpns_paravirt_membar_sync(void);
void rumpns_paravirt_membar_sync(void)
{
    __sync_synchronize();
}

static int (*irq_handler)(void *);
static void *irq_arg;

int rumpcomp_pci_irq_map(unsigned bus, unsigned dev, unsigned fun, int line, unsigned cookie)
{
    (void)line;
    (void)cookie;
    return ours(bus, dev, fun) ? 0 : ENXIO;
}

/* the interrupt thread: each time the card interrupts, its handler, in
   the rump kernel */
static void *irq_thread(void *unused)
{
    (void)unused;
    int fd = vfiodev_irq(gate, 0);
    if (fd < 0) {
        fprintf(stderr, "rumpnic: the card's interrupt: %s\n", strerror(errno));
        return 0;
    }
    rumpuser_component_kthread();
    for (;;) {
        uint64_t n;
        if (read(fd, &n, sizeof n) != (ssize_t)sizeof n) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "rumpnic: interrupt: %s\n", strerror(errno));
            return 0;
        }
        rumpuser_component_schedule(0);
        irq_handler(irq_arg);
        rumpuser_component_unschedule();
        vfiodev_irq_done(gate, 0);
    }
}

void *rumpcomp_pci_irq_establish(unsigned cookie, int (*handler)(void *), void *arg)
{
    (void)cookie;
    if (irq_handler)
        return 0;                       /* (one card, one vector) */
    irq_handler = handler;
    irq_arg = arg;
    pthread_t t;
    if (pthread_create(&t, 0, irq_thread, 0) != 0)
        return 0;
    return (void *)irq_handler;
}

int rumpcomp_pci_dmalloc(size_t size, size_t align, unsigned long *pap, unsigned long *vap)
{
    uint64_t bus;
    void *va = size <= DMA_MAX && align <= DMA_MAX ? vfiodev_dma_alloc(gate, size, align ? align : 8, 0, &bus) : 0;
    if (!va)
        return ENOMEM;
    *pap = (unsigned long)bus;
    *vap = (unsigned long)va;
    return 0;
}

void rumpcomp_pci_dmafree(unsigned long vacookie, size_t size)
{
    vfiodev_dma_free(gate, (void *)vacookie, size);
}

int rumpcomp_pci_dmamem_map(struct rumpcomp_pci_dmaseg *segs, size_t nseg, size_t totlen, void **vap)
{
    (void)totlen;
    if (nseg != 1)
        return EOPNOTSUPP;              /* (every allocation is one piece) */
    *vap = (void *)segs[0].ds_vacookie;
    return 0;
}

unsigned long rumpcomp_pci_virt_to_mach(void *va)
{
    uint64_t bus = vfiodev_dma_bus(gate, va);
    if (!bus)
        fprintf(stderr, "rumpnic: %p is not DMA memory\n", va);
    return (unsigned long)bus;
}

/* ---- the interfaces in the rump kernel: NetBSD's ioctls ---- */

/* NetBSD's struct ifreq (amd64: the name, then a union as large as a
   sockaddr_storage), struct ifdrv and the bridge's struct ifbreq; the
   ioctl numbers are NetBSD's _IOW('i', n, type) */
struct nb_ifreq {
    char name[16];
    union {
        short flags;
        uint8_t space[128];
    } u;
};
struct nb_ifdrv {
    char name[16];
    unsigned long cmd;
    size_t len;
    void *data;
};
struct nb_ifbreq {
    char ifsname[16];
    uint32_t ifsflags;
    uint8_t state, priority, path_cost, portno;
};
#define NB_IOW(n, size)  (0x80000000UL | ((unsigned long)(size) & 0x1FFF) << 16 | (unsigned long)'i' << 8 | (n))
#define NB_IOWR(n, size) (0xC0000000UL | ((unsigned long)(size) & 0x1FFF) << 16 | (unsigned long)'i' << 8 | (n))
#define NB_SIOCSIFFLAGS  NB_IOW(16, sizeof(struct nb_ifreq))
#define NB_SIOCGIFFLAGS  NB_IOWR(17, sizeof(struct nb_ifreq))
#define NB_SIOCIFCREATE  NB_IOW(122, sizeof(struct nb_ifreq))
#define NB_SIOCSDRVSPEC  NB_IOW(123, sizeof(struct nb_ifdrv))
#define NB_IFF_UP        0x0001
#define NB_AF_LOCAL      1
#define NB_SOCK_DGRAM    2
#define NB_BRDGADD       0

static int sock;

/* NetBSD's struct if_laddrreq and sockaddr_dl (amd64), for the card's
   link-layer address */
struct nb_sockaddr_dl {
    uint8_t len, family;
    uint16_t index;
    uint8_t type, nlen, alen, slen;
    uint8_t data[24];
};
struct nb_if_laddrreq {
    char name[16];
    uint32_t flags, prefixlen;
    union { struct nb_sockaddr_dl dl; uint8_t space[128]; } addr, dstaddr;
};
#define NB_SIOCALIFADDR  NB_IOW(28, sizeof(struct nb_if_laddrreq))
#define NB_SIOCGLIFADDR  NB_IOWR(29, sizeof(struct nb_if_laddrreq))
#define NB_AF_LINK       18
#define NB_IFLR_ACTIVE   0x4000

/* The card's own MAC goes to the TAP, so the machine is the one it always
   was to the network (one DHCP lease, not a new one each boot); the rump
   side takes a random local one instead: the bridge keeps for the card's
   own stack what is sent to the card's active address, and nothing in the
   rump kernel ever sends. */
static int card_mac(const char *nic, uint8_t mac[6])
{
    int ls = rump_sys_socket(NB_AF_LINK, NB_SOCK_DGRAM, 0);
    if (ls < 0)
        return -1;
    struct nb_if_laddrreq q;
    memset(&q, 0, sizeof q);
    snprintf(q.name, sizeof q.name, "%s", nic);
    q.addr.dl.len = sizeof q.addr.dl;
    q.addr.dl.family = NB_AF_LINK;
    q.addr.dl.alen = 6;
    int r = -1;
    if (rump_sys_ioctl(ls, NB_SIOCGLIFADDR, &q) == 0 && q.addr.dl.alen == 6 &&
        q.addr.dl.nlen <= sizeof q.addr.dl.data - 6) {
        memcpy(mac, q.addr.dl.data + q.addr.dl.nlen, 6);
        uint8_t other[6];
        if (getentropy(other, sizeof other) == 0) {
            other[0] = (uint8_t)((other[0] & 0xFC) | 2);     /* local, unicast */
            memset(&q.addr, 0, sizeof q.addr);
            q.addr.dl.len = sizeof q.addr.dl;
            q.addr.dl.family = NB_AF_LINK;
            q.addr.dl.alen = 6;
            memcpy(q.addr.dl.data, other, 6);
            q.flags = NB_IFLR_ACTIVE;
            r = rump_sys_ioctl(ls, NB_SIOCALIFADDR, &q) == 0 ? 0 : -1;
        }
    }
    int e = errno;
    rump_sys_close(ls);
    errno = e;
    return r;
}

/* the TAP's (Rainyday's) address: SIOCSIFHWADDR, before it is up */
static int set_tap_mac(const char *ifname, const uint8_t mac[6])
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return -1;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, sizeof r.ifr_name, "%s", ifname);
    r.ifr_hwaddr.sa_family = 1;         /* ARPHRD_ETHER */
    memcpy(r.ifr_hwaddr.sa_data, mac, 6);
    int ok = ioctl(s, SIOCSIFHWADDR, &r) == 0;
    int e = errno;
    close(s);
    errno = e;
    return ok ? 0 : -1;
}

static int if_flags(const char *name, short *flags)
{
    struct nb_ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.name, sizeof r.name, "%s", name);
    if (rump_sys_ioctl(sock, NB_SIOCGIFFLAGS, &r) < 0)
        return -1;
    *flags = r.u.flags;
    return 0;
}

static int if_up(const char *name)
{
    short f;
    if (if_flags(name, &f) < 0)
        return -1;
    struct nb_ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.name, sizeof r.name, "%s", name);
    r.u.flags = (short)(f | NB_IFF_UP);
    return rump_sys_ioctl(sock, NB_SIOCSIFFLAGS, &r);
}

static int if_create(const char *name)
{
    struct nb_ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.name, sizeof r.name, "%s", name);
    return rump_sys_ioctl(sock, NB_SIOCIFCREATE, &r);
}

static int bridge_add(const char *bridge, const char *member)
{
    struct nb_ifbreq b;
    memset(&b, 0, sizeof b);
    snprintf(b.ifsname, sizeof b.ifsname, "%s", member);
    struct nb_ifdrv d;
    memset(&d, 0, sizeof d);
    snprintf(d.name, sizeof d.name, "%s", bridge);
    d.cmd = NB_BRDGADD;
    d.len = sizeof b;
    d.data = &b;
    return rump_sys_ioctl(sock, NB_SIOCSDRVSPEC, &d);
}

/* ---- the card ---- */

/* the first network card in /dev/vfio that we can have */
static struct vfiodev *find_nic_once(const char **why, int *busy)
{
    DIR *dir = opendir("/dev/vfio");
    struct dirent *e;
    struct vfiodev *d = 0;
    *busy = 0;
    *why = "no network card in /dev/vfio";
    while (dir && !d && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "vfio"))
            continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/vfio/%s", e->d_name);
        const char *w;
        if (!(d = vfiodev_open(path, 0, &w))) {
            if (errno == EBUSY)
                *busy = 1;              /* (another driver has it, perhaps only to look) */
            if (verbose)
                fprintf(stderr, "rumpnic: %s: %s: %s\n", path, w, strerror(errno));
            continue;
        }
        if (vfiodev_cfg_read32(d, 0x08) >> 24 != 0x02) {    /* (class: network controller) */
            vfiodev_close(d);
            d = 0;
        }
    }
    if (dir)
        closedir(dir);
    errno = d ? 0 : ENODEV;
    return d;
}

/* The same, again while a group was busy, in -w mode: drivers that init
   starts together each open every group to look at its class, and a
   group opens once, so the one we want may be busy for a moment. Ten
   tries a second apart; a group busy for longer has its driver. */
static struct vfiodev *find_nic(const char **why, int patient)
{
    for (int i = 0;; i++) {
        int busy;
        struct vfiodev *d = find_nic_once(why, &busy);
        if (d || !busy || !patient || i == 10)
            return d;
        sleep(1);
    }
}

/* the system calls the rump kernel makes once it runs: its threads,
   locks and clocks (librumpuser), the card (vfiodev), the TAP (virtif) */
static const int allowed[] = {
    SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64,
    SYS_ioctl, SYS_poll, SYS_ppoll, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_madvise, SYS_brk,
    SYS_futex, SYS_clone, SYS_clone3, SYS_set_robust_list, SYS_rseq, SYS_sched_yield,
    SYS_sched_getaffinity, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn,
    SYS_restart_syscall, SYS_pause, SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime,
    SYS_clock_getres, SYS_gettimeofday, SYS_getrandom, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
};
#define DMA_RESERVE (56u << 20)         /* RUMP_MEMLIMIT and the card's rings (vfiodev has 64 MiB) */

/* a crash: where (the return addresses, for addr2line on the binary) */
static void crashed(int sig)
{
    void *pc[32];
    int n = backtrace(pc, 32);
    char line[64];
    int k = snprintf(line, sizeof line, "rumpnic: signal %d at:", sig);
    (void)!write(2, line, (size_t)k);
    for (int i = 0; i < n; i++) {
        k = snprintf(line, sizeof line, " %p", pc[i]);
        (void)!write(2, line, (size_t)k);
    }
    (void)!write(2, "\n", 1);
    signal(sig, SIG_DFL);
    raise(sig);
}

/* the TAP virtif made (it always asks for tun<unit>, here tun0), renamed
   in Rainyday to name; the name it got goes in out */
static int rename_tap(const char *name, char out[IF_NAMESIZE])
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, sizeof r.ifr_name, "tun0");
    int ok = s >= 0 && ioctl(s, SIOCGIFINDEX, &r) == 0;
    int index = r.ifr_ifindex;
    snprintf(r.ifr_newname, sizeof r.ifr_newname, "%s", name);
    ok = ok && ioctl(s, SIOCSIFNAME, &r) == 0;
    memset(&r, 0, sizeof r);
    r.ifr_ifindex = index;              /* (what %d became) */
    ok = ok && ioctl(s, SIOCGIFNAME, &r) == 0;
    if (ok)
        snprintf(out, IF_NAMESIZE, "%s", r.ifr_name);
    int e = errno;
    if (s >= 0)
        close(s);
    errno = e;
    return ok ? 0 : -1;
}

static int fail(void)
{
    if (wait_mode)
        sleep(5);                       /* (init respawns us: not too fast) */
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);      /* (a log: each line as it comes) */
    signal(SIGSEGV, crashed);
    signal(SIGBUS, crashed);
    const char *user = 0, *name = "eth%d";
    for (int c; (c = getopt(argc, argv, "vwn:u:")) != -1;)
        switch (c) {
        case 'v': verbose = 1; break;
        case 'w': wait_mode = 1; break;
        case 'n': name = optarg; break;
        case 'u': user = optarg; break;
        default:
            fprintf(stderr, "usage: rumpnic [-v] [-w] [-n NAME] [-u USER] [GROUP]\n");
            return 2;
        }
    int a = optind;
    const char *why = "";
    gate = a < argc ? vfiodev_open(argv[a], 0, &why) : find_nic(&why, wait_mode);
    if (!gate) {
        if (wait_mode && errno == ENODEV)
            for (;;)
                pause();                /* no card for us on this machine */
        fprintf(stderr, "rumpnic: %s: %s\n", why, strerror(errno));
        return fail();
    }
    uint32_t id = vfiodev_cfg_read32(gate, 0);
    if (vfiodev_irq_single(gate) < 0) {
        fprintf(stderr, "rumpnic: %s has neither MSI nor its interrupt pin\n", vfiodev_name(gate));
        return fail();
    }
    vfiodev_bus_master(gate, 1);        /* (the driver resets the card as it attaches) */
    if (!getenv("RUMP_MEMLIMIT"))
        setenv("RUMP_MEMLIMIT", "40m", 1);   /* (within the gate's DMA memory) */
    if (verbose && !getenv("RUMP_VERBOSE"))
        setenv("RUMP_VERBOSE", "1", 1);  /* (-v: the rump kernel's autoconf messages too) */
    if (!getenv("RUMP_NCPU"))
        setenv("RUMP_NCPU", "1", 1);
    int e = rump_init();
    if (e) {
        fprintf(stderr, "rumpnic: rump_init: %d\n", e);
        return fail();
    }
    sock = rump_sys_socket(NB_AF_LOCAL, NB_SOCK_DGRAM, 0);
    if (sock < 0) {
        fprintf(stderr, "rumpnic: a socket in the rump kernel: %d\n", errno);
        return fail();
    }
    static const char *const names[] = { "wm0", "igc0", "re0", "rge0", "pcn0", "vioif0" };
    const char *nic = 0;
    short f;
    for (unsigned i = 0; i < sizeof names / sizeof names[0] && !nic; i++)
        if (if_flags(names[i], &f) == 0)
            nic = names[i];
    if (!nic) {
        fprintf(stderr, "rumpnic: no NetBSD driver took %s (%04x:%04x)\n", vfiodev_name(gate),
                id & 0xFFFF, id >> 16);
        if (wait_mode)
            for (;;)
                pause();                /* (held: the next rumpnic takes the next card) */
        return fail();
    }
    if (if_create("virt0") < 0 || if_create("bridge0") < 0 ||
        bridge_add("bridge0", nic) < 0 || bridge_add("bridge0", "virt0") < 0 ||
        if_up(nic) < 0 || if_up("virt0") < 0 || if_up("bridge0") < 0) {
        fprintf(stderr, "rumpnic: bridging %s: %d\n", nic, errno);
        return fail();
    }
    char ifname[IF_NAMESIZE];
    if (rename_tap(name, ifname) < 0) {
        fprintf(stderr, "rumpnic: naming tun0 %s: %s\n", name, strerror(errno));
        return fail();
    }
    uint8_t mac[6];
    if (card_mac(nic, mac) < 0 || set_tap_mac(ifname, mac) < 0)
        fprintf(stderr, "rumpnic: %s keeps a random address (the card's: %s)\n", ifname, strerror(errno));
    else if (verbose)
        printf("rumpnic: %s has %s's address %02x:%02x:%02x:%02x:%02x:%02x\n", ifname, nic,
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    /* root no longer needed: the rest of the DMA memory taken now (finding
       its addresses without an IOMMU takes privilege), then the user */
    if (user && (vfiodev_dma_reserve(gate, DMA_RESERVE) < 0 ||
                 confine_become("rumpnic", user, allowed, (int)(sizeof allowed / sizeof allowed[0])) < 0)) {
        fprintf(stderr, "rumpnic: giving up root: %s\n", strerror(errno));
        return fail();
    }
    printf("rumpnic: %s (%04x:%04x at %s) bridged to %s%s%s\n", nic, id & 0xFFFF, id >> 16,
           vfiodev_name(gate), ifname, user ? ", as " : "", user ? user : "");
    fflush(stdout);
    for (;;)
        pause();
}
