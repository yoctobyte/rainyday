/* Rainyday: /proc. Ordinary ramfs directories whose files are generated when
   read (inode->gen): system-wide files at boot, a /proc/<pid> directory per
   process from creation to reaping. What busybox's ps, top, free, uptime,
   df and mount read. */
#include "../psi.h"
#include "../bpfdev.h"
#include "../cgroup.h"
#include "config.h"
#include "../sysrq.h"
#include "../kprof.h"
#include "../dev/input.h"
#include "../fs.h"
#include "../random.h"
#include "../proc.h"
#include "../coredump.h"
#include "../vdso.h"
#include "../cred.h"
#include "../mm.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../kmalloc.h"

extern uint64_t boot_epoch;
#include "../tty.h"
#include "../errno.h"
#include "../ns.h"
#include "../dev/blk.h"
#include "../net/net.h"
#include "../net/socket.h"
#include "../multiboot.h"
#include "../uaccess.h"
#include "../uabi.h"
#include "../keys.h"
#include "../mm/swap.h"
#include "../mm/vm.h"
#include "asm/smp.h"
#include "asm/setup.h"

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

static struct inode *sysdir;            /* /proc/sys */

static struct inode *mkgen(const char *path, uint32_t mode, long (*gen)(struct inode *, char *, size_t), int arg)
{
    struct inode *ip = 0;
    if (fs_create(fs_ipath(mount_procroot()), path, mode, &ip) < 0 && !ip)
        return 0;                       /* (no memory) */
    ip->gen = gen;
    ip->arg = arg;
    return ip;
}

/* ---- system-wide ---- */

static long gen_meminfo(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    uint64_t total = frames_total() * 4, free_kb = frames_free() * 4;
    APPEND("MemTotal:       %8llu kB\n", total);
    APPEND("MemFree:        %8llu kB\n", free_kb);
    APPEND("MemAvailable:   %8llu kB\n", free_kb + (unsigned long long)ext2_cached * 4);
    APPEND("Buffers:        %8lu kB\n", 0UL);
    APPEND("Cached:         %8lu kB\n", (unsigned long)((ext2_cached + fs_shmem) * 4));      /* (shared memory in it, as Linux; not in MemAvailable: it cannot go) */
    APPEND("SwapCached:     %8lu kB\n", 0UL);
    APPEND("Shmem:          %8lu kB\n", (unsigned long)(fs_shmem * 4));
    uint64_t swt, swf;
    swap_totals(&swt, &swf);
    APPEND("SwapTotal:      %8llu kB\n", swt);
    APPEND("SwapFree:       %8llu kB\n", swf);
    /* (Linux's commit accounting: no overcommit bookkeeping here, so what is in use; the limit memory
       and swap. Windows programs under NOT read them as the commit charge) */
    APPEND("CommitLimit:    %8llu kB\n", total + swt);
    APPEND("Committed_AS:   %8llu kB\n", total - free_kb);
    struct kmalloc_stats ks;
    kmalloc_stats(&ks);
    APPEND("Slab:           %8llu kB\n", ks.slab_frames * 4);
    APPEND("PageTables:     %8llu kB\n", page_tables * 4);
    APPEND("AnonHugePages:  %8llu kB\n", huge_pages * (HUGE_SIZE / 1024));     /* (transparent huge pages: ticket 0107) */
    APPEND("VmallocUsed:    %8llu kB\n", ks.vmalloc_pages * 4);
    APPEND("VmallocHigh:    %8llu kB\n", ks.vmalloc_used >> 10);
    APPEND("KmallocSmall:   %8llu\n", ks.small_live);
    return len;
}

static long gen_swaps(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return swap_proc_swaps(buf, n);
}

/* /proc/vmstat: the swap counters (Linux's names; the rest of its fields
   not kept here, so not shown) */
static long gen_vmstat(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    uint64_t c[5];
    swap_counts(&c[0], &c[1]);
    swap_zcounts(&c[2], &c[3], &c[4]);
    return ksnprintf(buf, n, "pswpin %llu\npswpout %llu\nzswpin %llu\nzswpout %llu\nzswpwb %llu\n",
                     (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
                     (unsigned long long)c[3], (unsigned long long)c[4]);
}

static long gen_uptime(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    uint64_t u, sy, id, st;
    cpu_times(-1, &u, &sy, &id, &st);
    uint64_t t = ticks, i = id / (1000000000 / HZ);
    int64_t s = (int64_t)(t / HZ), cs = (int64_t)(t % HZ * (1000000000 / HZ));
    timens_apply(7, &s, &cs, 1);        /* (the reader's time namespace's boot time) */
    APPEND("%llu.%02llu %llu.%02llu\n", (unsigned long long)s, (unsigned long long)(cs / 10000000),
           i / HZ, i % HZ * 100 / HZ);
    return len;
}

static int blocked;                     /* count_procs's: in uninterruptible sleep */

static int count_procs(int *running, int *last)
{
    int n = 0;
    *running = 0;
    blocked = 0;
    *last = last_pid;                   /* (the pid given last, as Linux: not the highest, which stays put once pids wrap) */
    for (int i = 0; i < proc_hi; i++) {
        if (procs[i].state == P_UNUSED || procs[i].state == P_EMBRYO)
            continue;
        n++;
        if (procs[i].state == P_RUNNING || procs[i].state == P_RUNNABLE)
            (*running)++;
        else if (procs[i].state == P_SLEEPING && procs[i].nointr)
            blocked++;
    }
    return n;
}

static long gen_loadavg(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    int running, last, all = count_procs(&running, &last);
    unsigned long a[3];
    psi_loadavg(&a[0], &a[1], &a[2]);   /* (11 bits of fraction: Linux's LOAD_INT, LOAD_FRAC) */
    APPEND("%lu.%02lu %lu.%02lu %lu.%02lu %d/%d %d\n", a[0] >> 11, ((a[0] & 2047) * 100) >> 11,
           a[1] >> 11, ((a[1] & 2047) * 100) >> 11, a[2] >> 11, ((a[2] & 2047) * 100) >> 11, running, all, last);
    return len;
}

/* /proc/pressure/cpu, memory, io (psi.c) */
static long gen_pressure(struct inode *ip, char *buf, size_t n)
{
    long len = psi_show(0, (int)ip->arg, buf, n);
    return len < (long)n ? len : (long)n;
}

static long gen_version(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    APPEND("Linux version 6.0.0-rainyday (rainyday@rainyday) (built by " RAINYDAY_TOOLCHAIN ") #1 Rainyday\n");
    return len;
}

/* the kernel's command line, as the loader gave it */
static long gen_cmdline(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    const char *c = boot.cmdline;
    while (*c == ' ')
        c++;
    APPEND("%s\n", c);
    return len;
}

/* /proc/PID/mounts, mountinfo: that process's mount namespace's, as
   Linux (systemd: a service's mounts are not its manager's) */
static long gen_mountinfo(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = ip->arg > 0 ? proc_find(ip->arg) : 0;
    if (ip->arg > 0 && !p)
        return 0;                       /* (gone) */
    return mount_describe_info(p, buf, n);
}

static long gen_locks(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return lock_describe(buf, n);
}

static long gen_keys(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return keys_proc_keys(buf, n);
}

static long gen_key_users(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return keys_proc_users(buf, n);
}

/* /proc/sys/kernel/keys/maxkeys, maxbytes, root_maxkeys, root_maxbytes:
   the quotas keys.c keeps and enforces (root's 0644; not below 0) */
static long sysctl_key_limit(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int *lim = keys_limit_ptr((int)ip->arg), v = lim ? *lim : 0;
    if (!lim)
        return -EIO;
    long r = sysctl_int(&v, off, buf, n, write);
    if (write && r > 0) {
        if (v < 0)
            return -EINVAL;
        *lim = v;
    }
    return r;
}

static long gen_mounts(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = ip->arg > 0 ? proc_find(ip->arg) : 0;
    if (ip->arg > 0 && !p)
        return 0;
    return mount_describe(p, buf, n);
}

static long gen_filesystems(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    APPEND("nodev\trootfs\nnodev\tramfs\nnodev\ttmpfs\nnodev\tdevtmpfs\nnodev\tproc\n"
           "nodev\tdevpts\nnodev\tsysfs\nnodev\tcgroup2\n\text2\n\text3\n\text4\n");
    return len;
}

/* the major numbers in use, by name, as Linux lists them (GRUB's probing
   and udev-less tools read it) */
static long gen_devices(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    /* every major served, by Linux's names: systemd's DeviceAllow=char-drm,
       block-* and the like are looked up here, and a name missing is a
       device its device program then refuses (logind's own open of
       /dev/dri/card0: gnome-shell had no GPU) */
    APPEND("Character devices:\n  1 mem\n  4 /dev/vc/0\n  4 tty\n  4 ttyS\n  5 /dev/tty\n"
           "  5 /dev/console\n  5 /dev/ptmx\n 10 misc\n 13 input\n 29 fb\n 81 video4linux\n"
           "116 alsa\n136 pts\n166 ttyACM\n188 ttyUSB\n189 usb_device\n226 drm\n241 vfio\n252 rtc\n\n"
           "Block devices:\n  7 loop\n  8 sd\n 11 sr\n 43 nbd\n179 mmc\n252 zram\n254 virtblk\n259 blkext\n");
    return len;
}

static long gen_input_devices(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return input_proc_devices(buf, n);
}

static long gen_net_dev(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_dev(buf, n);
}

static long gen_net_route(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_route(buf, n);
}

static long gen_net_arp(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_arp(buf, n);
}

static long gen_net_tcp(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_sockets(buf, n, 6);
}

static long gen_net_udp(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_sockets(buf, n, 17);
}

static long gen_net_tcp6(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_sockets(buf, n, 0x100 | 6);
}

static long gen_net_udp6(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return net_proc_sockets(buf, n, 0x100 | 17);
}

/* /proc/net/if_inet6: address, index, prefix length, scope, flags, name (as Linux) */
static long gen_net_if_inet6(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    if (loopback_ok())
        len += ksnprintf(buf + len, n - (size_t)len, "00000000000000000000000000000001 01 80 10 80       lo\n");
    struct ip6_addr_info x;
    for (int i = 0, r; (r = ip6_addr_at(i, &x)) >= 0 && len < (long)n; i++) {
        struct netdev *d = r ? netdev_by_index(x.index) : 0;
        if (!d || !d->used)
            continue;
        char hx[33];
        for (int k = 0; k < 16; k++)
            ksnprintf(hx + 2 * k, 3, "%02x", x.a[k]);
        int sc = x.scope == 253 ? 0x20 : x.scope == 254 ? 0x10 : x.scope == 200 ? 0x40 : 0;
        len += ksnprintf(buf + len, n - (size_t)len, "%s %02x %02x %02x %02x %8s\n", hx, x.index, x.plen, sc,
                         x.flags, d->name);
    }
    return len < (long)n ? len : (long)n;
}

static long gen_net_unix(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return unix_proc(buf, n);
}

/* IPv6 and raw: none, but the files exist (netstat reads them) */
static long gen_net_none(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    APPEND("  sl  local_address                         remote_address                        "
           "st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n");
    return len;
}

static long gen_partitions(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    APPEND("major minor  #blocks  name\n\n");
    struct blkdev *d, *p;               /* each disk, then its partitions in order */
    for (int i = 0; (d = blk_nth(i)) != 0; i++) {
        if (!d->rw || d->partno || !d->sectors)
            continue;
        APPEND("%4u %7u %10llu %s\n", d->rdev >> 8, d->rdev & 0xFF, d->sectors / 2, d->name);
        for (uint32_t minor = d->rdev + 1; minor < d->rdev + VD_MINORS; minor++)
            if ((p = blk_find(minor)) != 0 && p->disk == d)
                APPEND("%4u %7u %10llu %s\n", p->rdev >> 8, p->rdev & 0xFF, p->sectors / 2, p->name);
    }
    return len;
}

static long gen_cpuinfo(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return arch_cpuinfo(buf, n);
}

static long gen_interrupts(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return arch_interrupts(buf, n);
}

static long gen_stat(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    long len = 0;
    uint64_t tick = 1000000000 / HZ;
    uint64_t user, sys, idle, steal;
    int running, last, all = count_procs(&running, &last);
    cpu_times(-1, &user, &sys, &idle, &steal);
    APPEND("cpu  %llu 0 %llu %llu 0 0 0 %llu 0 0\n", user / tick, sys / tick, idle / tick, steal / tick);
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online) {
            cpu_times(c, &user, &sys, &idle, &steal);
            APPEND("cpu%d %llu 0 %llu %llu 0 0 0 %llu 0 0\n", c, user / tick, sys / tick, idle / tick, steal / tick);
        }
    APPEND("intr %llu\nctxt 0\nbtime %llu\nprocesses %lu\nprocs_running %d\nprocs_blocked %d\n",
           irq_total(), boot_epoch, forks, running, blocked);
    (void)all, (void)last;
    return len;
}

static long gen_self(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "%d", current ? pid_vnr(current->tgid) : 1);
}

/* /proc/thread-self: the calling thread's own directory (Go programs: podman's namespaces) */
static long gen_thread_self(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "%d/task/%d", current ? pid_vnr(current->tgid) : 1, current ? pid_vnr(current->pid) : 1);
}

/* /proc/mounts: a link to self/mounts, as Linux (O_NOFOLLOW on it: ELOOP,
   systemd's test-fs-util; the reader's own mount namespace) */
static long gen_mounts_link(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "self/mounts");
}

/* ---- per process ---- */

static char state_char(struct proc *p)
{
    switch (p->state) {
    case P_RUNNING:
    case P_RUNNABLE: return 'R';
    case P_SLEEPING: return p->nointr ? 'D' : 'S';
    case P_ZOMBIE:   return 'Z';
    case P_STOPPED:  return 'T';
    default:         return 'X';
    }
}

static void mem_usage(struct proc *p, uint64_t *vsize, uint64_t *rss)
{
    *vsize = 0;
    *rss = 0;
    if (!p->mm)
        return;
    for (struct vma *v = p->mm->vmas; v; v = v->next) {
        *vsize += v->end - v->start;
        *rss += uvm_resident(p, v->start, v->end);
    }
}

static long gen_pid_stat(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return 0;
    long len = 0;
    uint64_t vsize, rss, ut, st;
    mem_usage(p, &vsize, &rss);
    thread_times(p, &ut, &st);
    ut /= 1000000000 / HZ;
    st /= 1000000000 / HZ;
    APPEND("%d (%s) %c %d %d %d %d %d 4194304 0 0 0 0 %llu %llu 0 0 %d %d 1 0 %llu %llu %llu",
           pid_vnr(p->pid), p->name, state_char(p), p->parent ? pid_vnr(p->parent->pid) : 0,
           pid_vnr(p->pgid), pid_vnr(p->sid), p->ctty ? (int)p->ctty->rdev : 0,
           p->ctty ? pid_vnr(p->ctty->fg_pgrp) : -1, ut, st,
           20 + p->nice, p->nice, p->start_tick, vsize, rss);
    APPEND(" 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
    return len;
}

/* /proc/<pid>/limits, as Linux words it */
static long gen_pid_limits(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return 0;
    static const char *const names[NRLIMIT] = {
        "Max cpu time", "Max file size", "Max data size", "Max stack size",
        "Max core file size", "Max resident set", "Max processes", "Max open files",
        "Max locked memory", "Max address space", "Max file locks", "Max pending signals",
        "Max msgqueue size", "Max nice priority", "Max realtime priority", "Max realtime timeout",
    };
    static const char *const units[NRLIMIT] = {
        "seconds", "bytes", "bytes", "bytes", "bytes", "bytes", "processes", "files", "bytes",
        "bytes", "locks", "signals", "bytes", "", "", "us",
    };
    long len = 0;
    APPEND("%-25s %-20s %-20s %-10s\n", "Limit", "Soft Limit", "Hard Limit", "Units");
    for (int r = 0; r < NRLIMIT; r++) {
        char soft[24], hard[24];
        if (p->rlim[r].cur == ~0ULL)
            ksnprintf(soft, sizeof soft, "unlimited");
        else
            ksnprintf(soft, sizeof soft, "%llu", p->rlim[r].cur);
        if (p->rlim[r].max == ~0ULL)
            ksnprintf(hard, sizeof hard, "unlimited");
        else
            ksnprintf(hard, sizeof hard, "%llu", p->rlim[r].max);
        APPEND("%-25s %-20s %-20s %-10s\n", names[r], soft, hard, units[r]);
    }
    return len;
}

static long gen_pid_statm(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return 0;
    uint64_t vsize, rss;
    mem_usage(p, &vsize, &rss);
    return ksnprintf(buf, n, "%llu %llu 0 0 0 0 0\n", vsize / PAGE_SIZE, rss);
}

static long gen_pid_status(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return 0;
    long len = 0;
    uint64_t vsize, rss;
    mem_usage(p, &vsize, &rss);
    static const char *const names[] = { "X (dead)", "X (dead)", "R (running)", "R (running)",
                                         "S (sleeping)", "Z (zombie)", "T (stopped)" };
    const char *state = p->pt_stopped ? "t (tracing stop)" :
                        (unsigned)p->state < sizeof names / sizeof names[0] ? names[p->state] : "?";
    struct proc *t = p->tracer ? proc_find(p->tracer) : 0;
    int threads = 0;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE && procs[i].tgid == p->tgid)
            threads++;
    APPEND("Name:\t%s\nUmask:\t%04o\nState:\t%s\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\nTracerPid:\t%d\n", p->name,
           (unsigned)(p->umask & 0777), state, pid_vnr(p->tgid), pid_vnr(p->pid), p->parent ? pid_vnr(p->parent->pid) : 0,
           t ? pid_vnr(t->tgid) : 0);
    /* its numbers in the reader's pid namespace and each one below it */
    static const char *const nsnames[] = { "NStgid", "NSpid", "NSpgid", "NSsid" };
    int ids[4] = { p->tgid, p->pid, p->pgid, p->sid };
    for (int k = 0; k < 4; k++) {
        int nrs[PIDNS_LEVELS];
        int c = pidns_levels(ids[k], pidns_active(current), nrs, PIDNS_LEVELS);
        APPEND("%s:", nsnames[k]);
        for (int j = 0; j < c; j++)
            APPEND("\t%d", nrs[j]);
        APPEND("\n");
    }
    APPEND("Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n", p->uid, p->euid, p->suid, p->fsuid,
           p->gid, p->egid, p->sgid, p->fsgid);
    APPEND("FDSize:\t%d\nGroups:\t", 64);    /* (crashpad wants Groups:, 0209; each id then a space, as Linux) */
    for (int g = 0; g < p->ngroups && g < 1024; g++)    /* (Linux: all; the file's page holds these) */
        APPEND("%u ", p->groups[g]);
    APPEND("\n");
    uint64_t lck = 0;                   /* (mlock's: LTP reads VmLck) */
    for (struct vma *v = p->mm ? p->mm->vmas : 0; v; v = v->next)
        if (v->flags & VMA_LOCKED)
            lck += v->end - v->start;
    APPEND("VmSize:\t%8llu kB\nVmLck:\t%8llu kB\nVmRSS:\t%8llu kB\n", vsize >> 10,
           (unsigned long long)lck >> 10, rss * 4);
    if (SWAP)
        APPEND("VmSwap:\t%8llu kB\n", (unsigned long long)swap_pages_of(p->mm) * 4);
    APPEND("Threads:\t%d\n", threads ? threads : 1);
    APPEND("CapInh:\t%016llx\nCapPrm:\t%016llx\nCapEff:\t%016llx\nCapBnd:\t%016llx\nCapAmb:\t%016llx\n",
           p->cap_inh, p->cap_perm, p->cap_eff, p->cap_bset, p->cap_amb);
    APPEND("NoNewPrivs:\t%d\nSeccomp:\t%d\nSeccomp_filters:\t%d\n", p->no_new_privs,
           p->seccomp_mode, seccomp_count(p));
    /* the CPUs it may run on (sched_setaffinity), as Linux prints them:
       hex in 32-bit groups, as wide as the CPUs there are; then as a list */
    {
        int nc = ncpu > 0 && ncpu <= 64 ? ncpu : 64;
        uint64_t online = nc >= 64 ? ~0ULL : (1ULL << nc) - 1;
        uint64_t m = p->cpus_allowed ? p->cpus_allowed & online : online;
        char hx[24];
        int h = 0;
        for (int d = (nc + 3) / 4 - 1; d >= 0; d--) {   /* (digit d: bits 4d..4d+3) */
            hx[h++] = "0123456789abcdef"[m >> (4 * d) & 15];
            if (d == 8)
                hx[h++] = ',';          /* (between the 32-bit groups) */
        }
        hx[h] = 0;
        APPEND("Cpus_allowed:\t%s\n", hx);
        APPEND("Cpus_allowed_list:\t");
        int first = 1;
        for (int c = 0; c < nc; c++) {
            if (!(m >> c & 1))
                continue;
            int e = c;
            while (e + 1 < nc && (m >> (e + 1) & 1))
                e++;
            if (e > c)
                APPEND("%s%d-%d", first ? "" : ",", c, e);
            else
                APPEND("%s%d", first ? "" : ",", c);
            first = 0;
            c = e;
        }
        APPEND("\nMems_allowed:\t1\nMems_allowed_list:\t0\n");
    }
    uint64_t ign = 0, cgt = 0;          /* (systemd reads SigCgt: does the service handle its reload signal) */
    for (int sig = 1; p->sighand && sig <= NSIG; sig++) {
        uint64_t h = p->sighand->act[sig].handler;
        if (h == SIG_IGN)
            ign |= 1ull << (sig - 1);
        else if (h != SIG_DFL)
            cgt |= 1ull << (sig - 1);
    }
    APPEND("SigPnd:\t%016llx\nShdPnd:\t%016llx\nSigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\n",
           p->sig_pending, 0ull, p->sig_blocked, ign, cgt);
    return len;
}

static long gen_pid_cmdline(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p || p->state == P_ZOMBIE)
        return 0;
    /* as Linux's: read from its memory, so a program that rewrote its
       argv (setproctitle) shows that; the arguments' last NUL overwritten,
       one string, on into the environment's space up to its first NUL */
    struct mm *m = p->mm ? mm_hold(p) : 0;
    if (m && m->arg_end > m->arg_start) {
        uint64_t k = m->arg_end - m->arg_start;
        long r = -1;
        char last;
        if (uvm_access(p, m, m->arg_end - 1, &last, 1, 0, 1) == 1) {
            if (last != 0 && m->env_start == m->arg_end && m->env_end > m->arg_end)   /* (the environment right after: not when PR_SET_MM moved them) */
                k = m->env_end - m->arg_start;
            if (k > n)
                k = n;
            r = uvm_access(p, m, m->arg_start, buf, k, 0, 1);
            if (r > 0 && last != 0) {
                size_t l = 0;
                while (l < (size_t)r && buf[l])
                    l++;
                r = (long)(l < (size_t)r ? l + 1 : l);
            }
        }
        mm_drop(m);
        if (r >= 0)
            return r;
    } else if (m) {
        mm_drop(m);
    }
    size_t len = (size_t)p->cmdline_len < n ? (size_t)p->cmdline_len : n;
    memcpy(buf, p->cmdline, len);
    return (long)len;
}

static long gen_pid_comm(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    return p ? ksnprintf(buf, n, "%s\n", p->name) : 0;
}

/* /proc/<pid>/comm written: the name, by the process's own threads only
   (pthread_setname_np), at most 15 bytes taken as they are (Linux's comm_write) */
static long pid_comm(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return -ESRCH;
    if (!write) {
        char t[24];
        long len = ksnprintf(t, sizeof t, "%s\n", p->name);
        if (off >= (uint64_t)len)
            return 0;
        if (n > (uint64_t)len - off)
            n = (uint64_t)len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    if (!current || current->tgid != p->tgid)
        return -EINVAL;
    char name[16];
    memset(name, 0, sizeof name);
    memcpy(name, buf, n > 15 ? 15 : n);
    memcpy(p->name, name, 16);
    return (long)n;
}

/* followed: the program itself, on the mount it was run from, whatever its
   name is now (as Linux's magic link: crun runs itself from a read-only
   mount and looks here whether it does) */
static int exe_magic(struct inode *ip, struct path *to)
{
    struct proc *p = proc_find(ip->arg);
    if (!p || !p->mm || !p->mm->exe)
        return -ENOENT;
    if (!ptrace_may_access_fs(p))
        return -EACCES;
    to->ip = p->mm->exe;
    to->mnt = p->mm->exe_mnt;
    return 0;
}

static long gen_pid_exe(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;                 /* (as maps, cwd, fd: only for those who may trace it) */
    return ksnprintf(buf, n, "%s", p ? p->exe : "");
}

/* /proc/<pid>/auxv: the auxiliary vector its program was started with,
   for those who may trace it */
static long gen_pid_auxv(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p || !p->mm || !ptrace_may_access_fs(p))
        return 0;
    size_t k = (size_t)p->mm->auxv_words * UWORD;
    if (k > n)
        k = n;
    for (size_t i = 0; (i + 1) * UWORD <= k; i++)
        put_word(buf + i * UWORD, p->mm->auxv[i]);
    return (long)k;
}

/* /proc/<pid>/environ: the environment its program was started with (as
   its stack holds it now), for those who may trace it */
static long gen_pid_environ(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (!p || p->state == P_ZOMBIE || !p->mm || !ptrace_may_access_fs(p))
        return 0;
    uint64_t k = p->mm->env_end - p->mm->env_start;
    if (k > n)
        k = n;
    struct mm *m = mm_hold(p);
    long r = k ? uvm_access(p, m, m->env_start, buf, k, 0, 1) : 0;
    mm_drop(m);
    return r < 0 ? 0 : r;
}

/* the regions, lowest first: range, rwxp/s, file offset, dev, inode, name */
/* by start, a heap sort (no recursion, n log n) */
static void vma_sort(struct vma **a, uint64_t n)
{
    for (uint64_t i = n / 2; i-- > 0;)
        for (uint64_t r = i, c; (c = 2 * r + 1) < n; r = c) {
            if (c + 1 < n && a[c + 1]->start > a[c]->start)
                c++;
            if (a[r]->start >= a[c]->start)
                break;
            struct vma *t = a[r]; a[r] = a[c]; a[c] = t;
        }
    for (uint64_t e = n; e-- > 1;) {
        struct vma *t = a[0]; a[0] = a[e]; a[e] = t;
        for (uint64_t r = 0, c; (c = 2 * r + 1) < e; r = c) {
            if (c + 1 < e && a[c + 1]->start > a[c]->start)
                c++;
            if (a[r]->start >= a[c]->start)
                break;
            t = a[r]; a[r] = a[c]; a[c] = t;
        }
    }
}

/* smaps' counts of one region (0216): its pages present and out. procfs
   is every port's, so no arch's dirty or accessed bits: a region's own
   pages (anonymous, or private copies) count dirty, a file's clean, and
   Referenced is Rss. Shared: the frame mapped more than once (pins of
   DMA not counted); Pss each page over its mappings, as Linux */
struct smaps_c { uint64_t size, rss, pss, sh_clean, sh_dirty, pr_clean, pr_dirty, anon, swap, locked; };

static void smaps_count(struct proc *p, struct vma *v, struct smaps_c *c)
{
    c->size += v->end - v->start;
    if (v->flags & VMA_IO)
        return;                         /* (device memory: no frames of RAM) */
    for (uint64_t va = uvm_next(p, v->start, v->end); va < v->end; va = uvm_next(p, va + PAGE_SIZE, v->end)) {
        uint64_t pa = PAGE_ROUND_DOWN(uvm_lookup(p, va));     /* (uvm's: nommu.c has them too) */
        if (!pa)
            continue;
        int refs = frame_refs(pa) - frame_pins(pa);
        if (refs < 1)
            refs = 1;
        int own = !v->ip || !v->shared;         /* (anonymous, or a private mapping's) */
        int dirty = !v->ip || (own && refs == 1);
        c->rss += PAGE_SIZE;
        c->pss += ((uint64_t)PAGE_SIZE << 12) / (uint64_t)refs;
        if (refs > 1)
            *(dirty ? &c->sh_dirty : &c->sh_clean) += PAGE_SIZE;
        else
            *(dirty ? &c->pr_dirty : &c->pr_clean) += PAGE_SIZE;
        if (!v->ip)
            c->anon += PAGE_SIZE;
        if (v->flags & VMA_LOCKED)
            c->locked += PAGE_SIZE;
    }
    if (SWAP && swap_used)
        for (uint64_t va = vm_next_soft(p->mm->pml4, v->start, v->end); va < v->end;
             va = vm_next_soft(p->mm->pml4, va + PAGE_SIZE, v->end))
            c->swap += PAGE_SIZE;
}

static long smaps_lines(char *buf, size_t n, long len, const struct smaps_c *c)
{
    APPEND("Size:           %8llu kB\nKernelPageSize: %8llu kB\nMMUPageSize:    %8llu kB\n"
           "Rss:            %8llu kB\nPss:            %8llu kB\nPss_Dirty:      %8llu kB\n"
           "Shared_Clean:   %8llu kB\nShared_Dirty:   %8llu kB\nPrivate_Clean:  %8llu kB\n"
           "Private_Dirty:  %8llu kB\nReferenced:     %8llu kB\nAnonymous:      %8llu kB\n"
           "KSM:                   0 kB\nLazyFree:              0 kB\nAnonHugePages:         0 kB\n"
           "ShmemPmdMapped:        0 kB\nFilePmdMapped:         0 kB\nShared_Hugetlb:        0 kB\n"
           "Private_Hugetlb:       0 kB\nSwap:           %8llu kB\nSwapPss:        %8llu kB\n"
           "Locked:         %8llu kB\n",
           c->size >> 10, (unsigned long long)(PAGE_SIZE >> 10), (unsigned long long)(PAGE_SIZE >> 10),
           c->rss >> 10, c->pss >> 22, (c->sh_dirty + c->pr_dirty) >> 10, c->sh_clean >> 10, c->sh_dirty >> 10,
           c->pr_clean >> 10, c->pr_dirty >> 10, c->rss >> 10, c->anon >> 10, c->swap >> 10, c->swap >> 10,
           c->locked >> 10);
    return len;
}

/* mode 0: maps; 1: smaps (each region's counts after its line); 2:
   smaps_rollup (one line for all, then the sums) */
static long gen_maps_mode(struct inode *ip, char *buf, size_t n, int mode);

static long gen_pid_maps(struct inode *ip, char *buf, size_t n)
{
    return gen_maps_mode(ip, buf, n, 0);
}

static long gen_pid_smaps(struct inode *ip, char *buf, size_t n)
{
    return gen_maps_mode(ip, buf, n, 1);
}

static long gen_pid_smaps_rollup(struct inode *ip, char *buf, size_t n)
{
    return gen_maps_mode(ip, buf, n, 2);
}

/* the column a region's name begins at (Linux's: 73, or 49 with 32 bits) */
#define MAPS_NAME ((long)(25 + 6 * sizeof(void *)))

static long gen_maps_mode(struct inode *ip, char *buf, size_t n, int mode)
{
    struct proc *p = proc_find(ip->arg);
    if (!p || !p->mm)
        return 0;
    if (!ptrace_may_access_fs(p))
        return -EACCES;                 /* (its layout: for those who may trace it) */
    /* the list is in no order: sorted once (picking the next lowest for
       each line was n^2 under the kernel lock, which stopped every other
       CPU for minutes with NOT's many thousand regions; 0153) */
    uint64_t nv = 0;
    for (struct vma *w = p->mm->vmas; w; w = w->next)
        nv += w->start < w->end;
    struct vma **vs = nv ? kmalloc(nv * sizeof *vs) : 0;
    if (nv && !vs)
        return -ENOMEM;
    uint64_t k = 0;
    for (struct vma *w = p->mm->vmas; w; w = w->next)
        if (w->start < w->end)
            vs[k++] = w;
    vma_sort(vs, nv);
    long len = 0;
    struct smaps_c sum;
    memset(&sum, 0, sizeof sum);
    if (mode == 2) {
        for (k = 0; k < nv; k++)
            smaps_count(p, vs[k], &sum);
        APPEND("%08llx-%08llx ---p 00000000 00:00 0 ", nv ? vs[0]->start : 0, nv ? vs[nv - 1]->end : 0);
        while (len < MAPS_NAME && len < (long)n)
            APPEND(" ");
        APPEND("[rollup]\n");
        len = smaps_lines(buf, n, len, &sum);
        kfree(vs);
        return len;
    }
    for (k = 0; k < nv && len < (long)n; k++) {      /* (past n: fs_gen asks again, larger) */
        struct vma *v = vs[k];
        char name[128] = "";
        const char *vn = vdso_name(v);  /* (an anonymous file, shown as Linux shows them) */
        if (vn)
            ksnprintf(name, sizeof name, "%s", vn);
        else if (v->ip && fs_name(0, v->ip, name, sizeof name) < 0)
            ksnprintf(name, sizeof name, "(deleted)");
        else if (!v->ip && !v->shared && p->mm->heap && v->start < p->mm->brk && v->end > p->mm->heap->start)   /* (all its parts) */
            ksnprintf(name, sizeof name, "[heap]");
        else if (v->end == p->mm->stack_top)
            ksnprintf(name, sizeof name, "[stack]");
        else if (v->file && (v->file->kind == FILE_VFIO_DEV || v->file->kind == FILE_VFIO_PLAT))
            ksnprintf(name, sizeof name, "anon_inode:[vfio-device]");   /* (as Linux names it) */
        uint32_t dev = v->ip && !vn ? (v->ip->dev ? v->ip->dev : 1) : 0;
        long line = len;                /* (as Linux: 8 digits at least, a space, the names in a column) */
        APPEND("%08llx-%08llx %c%c%c%c %08llx %02x:%02x %llu ", v->start, v->end,
               (v->prot & PROT_READ) ? 'r' : '-', (v->prot & PROT_WRITE) ? 'w' : '-',
               (v->prot & PROT_EXEC) ? 'x' : '-', v->shared ? 's' : 'p', v->ip && !vn ? v->off : 0,
               dev >> 8, dev & 0xFF, v->ip && !vn ? v->ip->ino : 0UL);
        while (name[0] && len - line < MAPS_NAME && len < (long)n)
            APPEND(" ");
        APPEND("%s\n", name);
        if (mode == 1) {
            struct smaps_c c;
            memset(&c, 0, sizeof c);
            smaps_count(p, v, &c);
            len = smaps_lines(buf, n, len, &c);
            APPEND("THPeligible:    0\nVmFlags:%s%s%s%s mr mw me%s%s\n", (v->prot & PROT_READ) ? " rd" : "",
                   (v->prot & PROT_WRITE) ? " wr" : "", (v->prot & PROT_EXEC) ? " ex" : "", v->shared ? " sh" : "",
                   (v->flags & VMA_LOCKED) ? " lo" : "", (v->flags & VMA_IO) ? " io pf dd" : "");
        }
    }
    kfree(vs);
    return len;
}

static long gen_pid_cwd(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;
    if (!p || !p->cwd.ip)
        return ksnprintf(buf, n, "/");
    int r = fs_path(p->cwd, buf, n);
    if (r < 0)
        return r == -ERANGE ? -ENAMETOOLONG : r;
    return (long)strlen(buf);
}

/* /proc/<pid>/root: its root (chroot) as the reader names it; pipewire
   and the portals open it to look for /.flatpak-info */
static long gen_pid_root(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;
    if (!p || !p->root.ip)
        return ksnprintf(buf, n, "/");
    int r = fs_path(p->root, buf, n);
    if (r < 0)
        return r == -ERANGE ? -ENAMETOOLONG : r;
    return (long)strlen(buf);
}

/* /proc and what is in it are the kernel's: a process changes nothing
   there (no chmod, no new names, none taken away), root neither */
int procfs_locked(struct inode *ip)
{
    return current && !cred_is_kernel() && mount_procroot() && ip->dev == mount_procroot()->dev;
}

/* /proc/<pid>/fd and ns: a symlink per entry, made on its first lookup
   and kept as the directory's child (named, as any link) until the
   process goes; one still open then (O_PATH) lives on, gone */
static struct inode *dynlink(struct inode *dir, const char *name, size_t len, uint64_t ino)
{
    for (struct dentry *d = dir->children; d; d = d->next)
        if (d->inode->ino == ino)
            return d->inode;
    struct inode *ip = kzalloc(sizeof *ip);
    struct dentry *d = kmalloc(sizeof *d);
    char *copy = kmalloc(len + 1);
    if (!ip || !d || !copy) {
        kfree(ip);
        kfree(d);
        kfree(copy);
        return 0;
    }
    memcpy(copy, name, len);
    copy[len] = 0;
    ip->ino = ino;
    ip->heap = 1;
    ip->nlink = 1;
    ip->dev = dir->dev;
    fs_named(ip, dir);
    d->name = copy;
    d->inode = ip;
    d->cookie = dentry_cookie();
    d->next = dir->children;
    dir->children = d;
    return ip;
}

static long gen_gone(struct inode *ip, char *buf, size_t n)
{
    (void)ip, (void)buf, (void)n;
    return -ENOENT;
}

static int magic_gone(struct inode *ip, struct path *to)
{
    (void)ip, (void)to;
    return -ENOENT;
}

/* the process is gone: so are its links (held ones when let go) */
static void dynlinks_drop(struct inode *dir)
{
    struct dentry *d;
    while ((d = dir->children)) {
        struct inode *ip = d->inode;
        dir->children = d->next;
        kfree(d->name);
        kfree(d);
        ip->gen = gen_gone;
        ip->magic = ip->magic ? magic_gone : 0;
        ip->fifo = 0;                   /* (a descriptor's pipe: fd_target's) */
        ip->nlink = 0;
        inode_reclaim(ip);
    }
}

/* a descriptor's link: arg is the pid, priv the descriptor */
#define FD_BITS 20
_Static_assert(NFILE <= 1 << FD_BITS, "FD_BITS");
#define FD_INO     (1ULL << 43)         /* their inode numbers: this, the pid, the descriptor */
#define FDINFO_INO (2ULL << 43)
#define FD_OF(ip)  ((int)(unsigned long)(ip)->priv)

static long gen_fdlink(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    int fd = FD_OF(ip);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;                 /* (checked when read or followed, not when looked up) */
    struct file *f = p && p->fdt && fd < p->fdt->max ? p->fdt->files[fd] : 0;
    if (!f)
        return ksnprintf(buf, n, "(closed)");
    if ((f->kind == FILE_CONSOLE || f->kind == FILE_PTM || f->kind == FILE_PIPE) && f->inode &&
        fs_name(f->mnt, f->inode, buf, n) == 0)
        return (long)strlen(buf);
    switch (f->kind) {
    case FILE_CONSOLE:
        if (f->tty->index >= 0)
            return ksnprintf(buf, n, "/dev/pts/%d", f->tty->index);
        return ksnprintf(buf, n, "/dev/console");
    case FILE_PTM:    return ksnprintf(buf, n, "/dev/ptmx");
    case FILE_PIPE:   return ksnprintf(buf, n, "pipe:[%llu]", pipe_id(f->pipe));     /* (an id, not an address) */
    case FILE_SOCKET: return ksnprintf(buf, n, "socket:[%llu]", f->sock->id);
    }
    if (FILE_IS_EVENT(f->kind))
        return event_name(f, buf, n);
    if (f->kind == FILE_SECCOMP)
        return ksnprintf(buf, n, "anon_inode:seccomp notify");
    if (f->kind == FILE_BPF)
        return ksnprintf(buf, n, bpf_is_map(f->priv) ? "anon_inode:bpf-map" : "anon_inode:bpf-prog");
    if (f->kind == FILE_LANDLOCK)
        return ksnprintf(buf, n, "anon_inode:[landlock-ruleset]");
    if (f->inode && fs_name(f->mnt, f->inode, buf, n) == 0)
        return (long)strlen(buf);
    return ksnprintf(buf, n, "/dev/null");
}

/* what a pipe's or socket's link is, followed (ticket 0121): an inode of
   the fd directory's, one per descriptor, with no name a path can reach
   ("fd/N"), as Linux's pipefs and sockfs inodes are: its owner and
   mode (S_IFIFO 0600, S_IFSOCK 0777 at first) and number. Opened, a pipe's joins
   the pipe (fifo_open: ip->fifo, set here as it is followed), as Linux's
   does; a socket's is ENXIO. */
static struct inode *fd_target(struct inode *link, struct file *f)
{
    struct inode *dir = link->dparent, *ip = 0;
    if (!dir)
        return 0;
    for (struct dentry *d = dir->children; d && !ip; d = d->next)
        if ((d->inode->mode & S_IFMT) != S_IFLNK && d->inode->hidden && d->inode->priv == link->priv)
            ip = d->inode;
    if (!ip) {
        char name[24];
        int k = ksnprintf(name, sizeof name, "fd/%d", FD_OF(link));
        struct dentry *d = kmalloc(sizeof *d);
        char *copy = kmalloc((size_t)k + 1);
        ip = kzalloc(sizeof *ip);
        if (!ip || !d || !copy) {
            kfree(ip);
            kfree(d);
            kfree(copy);
            return 0;
        }
        memcpy(copy, name, (size_t)k + 1);
        ip->heap = 1;
        ip->nlink = 1;
        ip->hidden = 1;
        ip->arg = link->arg;
        ip->priv = link->priv;
        ip->dev = dir->dev;
        fs_named(ip, dir);
        d->name = copy;
        d->inode = ip;
        d->cookie = dentry_cookie();
        d->next = dir->children;
        dir->children = d;
    }
    if (f->kind != FILE_PIPE && f->kind != FILE_SOCKET) {
        /* an event file, epoll, a pidfd...: Linux's anon inode (0600, no
           type, root's), so a stat by the link works where no path does
           (Chromium's zygote, chrooted, stats its descriptors; 0209) */
        ip->mode = 0600;
        ip->ino = 0x30000000 + ((uint64_t)(uintptr_t)f >> 4 & 0xFFFFFFF);
        ip->uid = ip->gid = 0;
        ip->fifo = 0;
        return ip;
    }
    int pipe = f->kind == FILE_PIPE;
    struct anon_own *own = pipe ? pipe_own(f->pipe) : &f->sock->own;
    ip->mode = (pipe ? S_IFIFO : S_IFSOCK) | own->mode;
    ip->ino = pipe ? pipe_id(f->pipe) : f->sock->id;
    ip->uid = own->uid;
    ip->gid = own->gid;
    ip->fifo = pipe ? f->pipe : 0;
    return ip;
}

/* followed: the file itself, where it was opened, as Linux's magic link:
   one with no name left (unlinked, still open: systemd's fd_reopen), on a
   mount that is nowhere (fsmount's: runc's /proc), or hidden by a later
   one; a symlink (an O_PATH one) is not followed on. By its text only what
   is no file of a filesystem */
static int fd_magic(struct inode *ip, struct path *to)
{
    struct proc *p = proc_find(ip->arg);
    int fd = FD_OF(ip);
    if (!p || !ptrace_may_access_fs(p))
        return MAGIC_TEXT;              /* (the text's own refusal) */
    struct file *f = p->fdt && fd < p->fdt->max ? p->fdt->files[fd] : 0;
    if (f && ((f->kind == FILE_PIPE && !f->inode) || f->kind == FILE_SOCKET)) {
        struct inode *t = fd_target(ip, f);
        if (!t)
            return -ENOMEM;
        *to = (struct path){ 0, t };
        return 0;
    }
    if (!f)
        return MAGIC_TEXT;
    if (f->inode) {                     /* (any kind opened by a name: a device, the console, /dev/null) */
        *to = (struct path){ f->mnt, f->inode };
        return 0;
    }
    struct inode *t = fd_target(ip, f); /* (nameless: an anon inode, as Linux) */
    if (!t)
        return -ENOMEM;
    *to = (struct path){ 0, t };
    return 0;
}

static int fd_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    int fd = 0;
    if (len == 0 || len > 7)
        return -ENOENT;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9')
            return -ENOENT;
        fd = fd * 10 + (name[i] - '0');
    }
    struct proc *p = proc_find(dir->arg);
    if (!p || !p->fdt || fd >= p->fdt->max || !p->fdt->files[fd])
        return -ENOENT;
    struct inode *ip = dynlink(dir, name, len, FD_INO + ((uint64_t)dir->arg << FD_BITS) + (uint64_t)fd);
    if (!ip)
        return -ENOMEM;
    ip->mode = S_IFLNK | 0700;
    ip->gen = gen_fdlink;
    ip->magic = fd_magic;
    ip->arg = dir->arg;
    ip->priv = (void *)(unsigned long)fd;
    *out = ip;
    return 0;
}

/* /proc/<pid>/fdinfo/<fd>: the descriptor's offset, flags, mount and
   inode, as Linux; a pidfd's process after them (systemd reads its Pid) */
static long gen_fdinfo(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    int fd = FD_OF(ip);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;
    struct file *f = p && p->fdt && fd < p->fdt->max ? p->fdt->files[fd] : 0;
    if (!f)
        return -ENOENT;
    int root = 0, mnt = f->inode ? mount_id_of((struct path){ f->mnt, f->inode }, &root) : 0;
    unsigned fl = (unsigned)f->flags | (p->fdt->cloexec[fd] ? 02000000u : 0);
    char oct[16];                       /* (ksnprintf has no %o) */
    int k = (int)sizeof oct - 1;
    oct[k] = 0;
    do {
        oct[--k] = (char)('0' + (fl & 7));
        fl >>= 3;
    } while (fl && k > 1);
    oct[--k] = '0';
    long len = ksnprintf(buf, n, "pos:\t%llu\nflags:\t%s\nmnt_id:\t%d\nino:\t%llu\n",
                         (unsigned long long)f->off, oct + k, mnt,
                         (unsigned long long)(f->inode ? f->inode->ino : 0));
    if (f->kind == FILE_INOTIFY && len < (long)n)
        len += inotify_fdinfo(f, buf + len, n - (size_t)len);
    if (f->kind == FILE_PIDFD && len < (long)n)
        len += pidfd_fdinfo(f, buf + len, n - (size_t)len);
    return len;
}

static int fdinfo_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    int fd = 0;
    if (len == 0 || len > 7)
        return -ENOENT;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9')
            return -ENOENT;
        fd = fd * 10 + (name[i] - '0');
    }
    struct proc *p = proc_find(dir->arg);
    if (!p || !p->fdt || fd >= p->fdt->max || !p->fdt->files[fd])
        return -ENOENT;
    struct inode *ip = dynlink(dir, name, len, FDINFO_INO + ((uint64_t)dir->arg << FD_BITS) + (uint64_t)fd);
    if (!ip)
        return -ENOMEM;
    ip->mode = S_IFREG | 0444;
    ip->uid = p->euid;
    ip->gid = p->egid;
    ip->gen = gen_fdinfo;
    ip->arg = dir->arg;
    ip->priv = (void *)(unsigned long)fd;
    *out = ip;
    return 0;
}

static int fdinfo_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                       uint32_t *mode);

static int fd_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                   uint32_t *mode)
{
    struct proc *p = proc_find(dir->arg);
    if (!p || !p->fdt)
        return -1;
    uint64_t seen = 0;
    for (int fd = 0; fd < p->fdt->max; fd++) {
        if (!p->fdt->files[fd])
            continue;
        if (seen++ == index) {
            ksnprintf(name, n, "%d", fd);
            *ino = FD_INO + ((uint64_t)dir->arg << FD_BITS) + (uint64_t)fd;
            *mode = S_IFLNK;
            return 0;
        }
    }
    return -1;
}

static int fdinfo_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                       uint32_t *mode)
{
    struct proc *p = proc_find(dir->arg);
    if (!p || !p->fdt)
        return -1;
    uint64_t seen = 0;
    for (int fd = 0; fd < p->fdt->max; fd++) {
        if (!p->fdt->files[fd])
            continue;
        if (seen++ == index) {
            ksnprintf(name, n, "%d", fd);
            *ino = FDINFO_INO + ((uint64_t)dir->arg << FD_BITS) + (uint64_t)fd;
            *mode = S_IFREG;
            return 0;
        }
    }
    return -1;
}

/* the same by place (dyn_next): the place is the descriptor's number, or
   the thread's slot, so one closed or gone between two getdents moves no
   other entry (rm -r of a process's files, ls of a busy task/) */
static int fd_next_kind(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino,
                        uint32_t *mode, uint64_t base, uint32_t kind)
{
    struct proc *p = proc_find(f->inode->arg);
    if (!p || !p->fdt)
        return 0;
    for (uint64_t fd = *pos; fd < (uint64_t)p->fdt->max; fd++) {
        if (!p->fdt->files[fd])
            continue;
        ksnprintf(name, n, "%d", (int)fd);
        *ino = base + ((uint64_t)f->inode->arg << FD_BITS) + fd;
        *mode = kind;
        *pos = fd + 1;
        return 1;
    }
    return 0;
}

static int fd_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    return fd_next_kind(f, pos, name, n, ino, mode, FD_INO, S_IFLNK);
}

static int fdinfo_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino,
                       uint32_t *mode)
{
    return fd_next_kind(f, pos, name, n, ino, mode, FDINFO_INO, S_IFREG);
}

/* /proc/<pid>/ns: a link for each namespace the process is in; followed,
   it is the namespace's file (ns.c), read, "uts:[4026531838]". arg: the
   pid, and which entry */
static const struct { const char *name; int kind; } ns_entries[] = {
    { "cgroup", NS_CGROUP }, { "ipc", NS_IPC }, { "mnt", NS_MNT }, { "net", NS_NET },
    { "pid", NS_PID }, { "pid_for_children", NS_PID }, { "time", NS_TIME },
    { "time_for_children", NS_TIME }, { "user", NS_USER }, { "uts", NS_UTS },
};
#define NS_ENTRIES (int)(sizeof ns_entries / sizeof ns_entries[0])

static struct ns *nslink_ns(struct inode *ip)
{
    struct proc *p = proc_find(ip->arg >> 4);
    if (p && !ptrace_may_access_fs(p))
        return 0;                       /* (read or followed: for those who may trace it) */
    if (p && strcmp(ns_entries[ip->arg & 15].name, "pid_for_children") == 0)
        return pidns_children(p);
    if (p && strcmp(ns_entries[ip->arg & 15].name, "time_for_children") == 0)
        return timens_children(p);
    return p ? ns_of(p, ns_entries[ip->arg & 15].kind) : 0;
}

static long gen_nslink(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg >> 4);
    if (p && !ptrace_may_access_fs(p))
        return -EACCES;
    struct ns *ns = nslink_ns(ip);
    if (ns && ns->kind == NS_PID && ns->pid.level > 0 && !ns->pid.init)
        return -ENOENT;                 /* (a pid namespace with no init yet) */
    return ns ? ns_link_text(ns, buf, n) : ksnprintf(buf, n, "(gone)");
}

static int nslink_target(struct inode *ip, struct path *to)
{
    struct ns *ns = nslink_ns(ip);
    if (!ns || (ns->kind == NS_PID && ns->pid.level > 0 && !ns->pid.init))
        return -ENOENT;                 /* (a pid namespace with no init yet: as Linux) */
    *to = fs_ipath(&ns->inode);
    return 0;
}

static int ns_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    struct proc *p = proc_find(dir->arg);
    if (!p)
        return -ENOENT;
    for (int i = 0; i < NS_ENTRIES; i++) {
        if (strlen(ns_entries[i].name) != len || memcmp(ns_entries[i].name, name, len) != 0)
            continue;
        struct inode *ip = dynlink(dir, name, len, 0x20000000 + ((uint64_t)dir->arg << 4) + (uint64_t)i);
        if (!ip)
            return -ENOMEM;
        ip->mode = S_IFLNK | 0777;
        ip->uid = p->euid;
        ip->gid = p->egid;
        ip->gen = gen_nslink;
        ip->magic = nslink_target;
        ip->arg = (dir->arg << 4) | i;
        *out = ip;
        return 0;
    }
    return -ENOENT;
}

static int ns_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                   uint32_t *mode)
{
    if (index >= (uint64_t)NS_ENTRIES || !proc_find(dir->arg))
        return -1;
    ksnprintf(name, n, "%s", ns_entries[index].name);
    *ino = 0x20000000 + ((uint64_t)dir->arg << 4) + index;
    *mode = S_IFLNK;
    return 0;
}

/* /proc/<gpid>, found without a path walk (which would read the name
   in the caller's pid namespace) */
static struct inode *pid_dir(int gpid)
{
    char name[16];
    ksnprintf(name, sizeof name, "%d", gpid);
    for (struct dentry *d = mount_procroot()->children; d; d = d->next)
        if (strcmp(d->name, name) == 0)
            return d->inode;
    return 0;
}

/* /proc as a process in a pid namespace below the first sees it: the
   directories of the processes it can see, by the numbers it knows them
   by. A user's lookup of a number in /proc: the name it has there (the
   global pid); 0: as it is. */
static int numeric(const char *name, size_t len, int *v)
{
    *v = 0;
    if (len == 0 || len > 9)
        return 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9')
            return 0;
        *v = *v * 10 + (name[i] - '0');
    }
    return 1;
}

/* the process an inode is the /proc/<pid> directory of (its global
   pid), or -1: pidfd_send_signal takes one for a pidfd, as Linux */
int procfs_dir_pid(struct inode *ip)
{
    if (!ip || (ip->mode & S_IFMT) != S_IFDIR || ip->hidden)
        return -1;                      /* (a thread's: not a process's) */
    for (struct dentry *d = mount_procroot()->children; d; d = d->next) {
        int v;
        if (d->inode == ip)
            return numeric(d->name, strlen(d->name), &v) && v > 0 ? v : -1;
    }
    return -1;
}

static int translating(struct inode *dir)
{
    return dir == mount_procroot() && current && !cred_is_kernel() && pidns_active(current)->pid.level > 0;
}

const char *procfs_lookup_name(struct inode *dir, const char *name, size_t *len, char *buf, size_t n)
{
    int v;
    if (!translating(dir) || !numeric(name, *len, &v))
        return name;
    int g = pid_global(v);
    *len = (size_t)ksnprintf(buf, n, g ? "%d" : "-", g);   /* ("-": no such entry) */
    return buf;
}

/* the name a listing of /proc shows for an entry; 0: not shown */
const char *procfs_list_name(struct inode *dir, const char *name, char *buf, size_t n)
{
    int g;
    if (!translating(dir) || !numeric(name, strlen(name), &g))
        return name;
    int v = pid_vnr(g);
    if (!v)
        return 0;
    ksnprintf(buf, n, "%d", v);
    return buf;
}

/* /proc/<pid>/task: the process's threads, each its /proc/<tid> */
static int task_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    int tid = 0;
    if (len == 0 || len > 9)
        return -ENOENT;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9')
            return -ENOENT;
        tid = tid * 10 + (name[i] - '0');
    }
    struct proc *t = proc_find_user(tid);
    if (!t || t->state == P_UNUSED || t->state == P_EMBRYO || t->tgid != dir->arg)
        return -ENOENT;
    return (*out = pid_dir(t->pid)) ? 0 : -ENOENT;
}

static int task_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                     uint32_t *mode)
{
    uint64_t seen = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *t = &procs[i];
        if (t->state == P_UNUSED || t->state == P_EMBRYO || t->tgid != dir->arg)
            continue;
        if (seen++ == index) {
            struct inode *ip = pid_dir(t->pid);
            if (!ip)
                return -1;
            ksnprintf(name, n, "%d", pid_vnr(t->pid));
            *ino = ip->ino;
            *mode = S_IFDIR;
            return 0;
        }
    }
    return -1;
}

/* task/'s link count: 2 and one per thread, as Linux (Chromium tells a
   single-threaded process by its 3, ThreadHelpers::IsSingleThreaded) */
static uint32_t task_nlink(struct inode *dir)
{
    uint32_t n = 2;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].state != P_EMBRYO && procs[i].tgid == dir->arg)
            n++;
    return n;
}

static int task_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino,
                     uint32_t *mode)
{
    for (uint64_t i = *pos; i < (uint64_t)proc_hi; i++) {
        struct proc *t = &procs[i];
        if (t->state == P_UNUSED || t->state == P_EMBRYO || t->tgid != f->inode->arg)
            continue;
        struct inode *ip = pid_dir(t->pid);
        if (!ip)
            return -ENOMEM;
        ksnprintf(name, n, "%d", pid_vnr(t->pid));
        *ino = ip->ino;
        *mode = S_IFDIR;
        *pos = i + 1;
        return 1;
    }
    return 0;
}

/* /proc/sys/kernel/overflowuid, overflowgid: the id a uid or gid
   with no mapping shows as (65534, as Linux; bwrap reads them) */
static long gen_overflow(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "65534\n");
}

/* /proc/sys/vm/max_map_count: the most regions a process may have (root
   sets it, 0 up, as Linux's) */
static long sysctl_max_map_count(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = max_map_count;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0)
        return -EINVAL;
    max_map_count = v;
    return r;
}

static long gen_cap_last_cap(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "%d\n", CAP_LAST_CAP);
}

/* /proc/sys/kernel/random: a UUID, fixed for the boot (boot_id) or new
   at every read (uuid); the pool reported full, as Linux 5.18+ does */
static long put_uuid(char *buf, size_t n, const uint8_t u[16])
{
    return ksnprintf(buf, n, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n",
                     u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12],
                     u[13], u[14], u[15]);
}

static void new_uuid(uint8_t u[16])
{
    random_bytes(u, 16);
    u[6] = (uint8_t)((u[6] & 0x0F) | 0x40);         /* version 4 */
    u[8] = (uint8_t)((u[8] & 0x3F) | 0x80);         /* RFC 4122 variant */
}

static long gen_random(struct inode *ip, char *buf, size_t n)
{
    static uint8_t boot_id[16];
    static int have_boot_id;
    uint8_t u[16];
    switch (ip->arg) {
    case 0:
        if (!have_boot_id) {
            new_uuid(boot_id);
            have_boot_id = 1;
        }
        return put_uuid(buf, n, boot_id);
    case 1:
        new_uuid(u);
        return put_uuid(buf, n, u);
    case 2:
    case 3:
        return ksnprintf(buf, n, "256\n");     /* entropy_avail, poolsize */
    case 4:
        return ksnprintf(buf, n, "60\n");      /* urandom_min_reseed_secs */
    default:
        return ksnprintf(buf, n, "256\n");     /* write_wakeup_threshold */
    }
}

static long gen_ngroups_max(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "%d\n", NGROUPS);
}

/* /proc/sys/kernel/randomize_va_space: 0 off, 1, 2 (or more: as 2); root
   may change it. Any integer is taken, as Linux takes it. */
/* /proc/sys/kernel/hostname, domainname (arg 1): the reader's UTS
   namespace's; a write (from the start) sets it, a newline ending it */
static long sysctl_utsname(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct ns *ns = ns_of(current, NS_UTS);
    char *name = ip->arg ? ns->uts.domain : ns->uts.host;
    if (write) {
        if (off != 0)
            return -EINVAL;
        uint64_t len = n;
        if (len && ((const char *)buf)[len - 1] == '\n')
            len--;
        if (len > 64)
            return -EINVAL;
        memcpy(name, buf, len);
        name[len] = 0;
        changed(&uts_changes);
        return (long)n;
    }
    char text[68];
    long len = ksnprintf(text, sizeof text, "%s\n", name);
    if (off >= (uint64_t)len)
        return 0;
    uint64_t k = (uint64_t)len - off < n ? (uint64_t)len - off : n;
    memcpy(buf, text + off, k);
    return (long)k;
}

/* an integer sysctl's text: read it, or (a write from the start) set *v
   from one integer, blanks around it; any other: EINVAL */
long sysctl_int(int *v, uint64_t off, void *buf, uint64_t n, int write)
{
    char text[24];
    if (write) {
        const char *s = buf;
        uint64_t i = 0;
        int neg = 0;
        long x = 0;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i < n && (s[i] == '-' || s[i] == '+'))
            neg = s[i++] == '-';
        int base = 10;                  /* (as Linux's proc_get_long: base 0, so 0x1b6 and 0666 too;
                                           systemd's kernel.sysrq = 0x01b6) */
        if (i + 1 < n && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X'))
            base = 16, i += 2;
        else if (i + 1 < n && s[i] == '0' && s[i + 1] >= '0' && s[i + 1] <= '7')
            base = 8;
        uint64_t digits = i;
        for (; i < n && x <= 0x7FFFFFFF; i++) {
            int d = s[i] >= '0' && s[i] <= '9' ? s[i] - '0'
                  : s[i] >= 'a' && s[i] <= 'f' ? s[i] - 'a' + 10
                  : s[i] >= 'A' && s[i] <= 'F' ? s[i] - 'A' + 10 : 99;
            if (d >= base)
                break;
            x = x * base + d;
        }
        if (off != 0 || i == digits || x > 0x7FFFFFFF)
            return -EINVAL;
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
            i++;
        if (i < n)
            return -EINVAL;
        *v = neg ? -(int)x : (int)x;
        return (long)n;
    }
    long len = ksnprintf(text, sizeof text, "%d\n", *v);
    if (off >= (uint64_t)len)
        return 0;
    uint64_t k = (uint64_t)len - off < n ? (uint64_t)len - off : n;
    memcpy(buf, text + off, k);
    return (long)k;
}

/* /proc/sys/fs/inotify: max_user_watches, max_user_instances,
   max_queued_events (arg: which; fs/inotify.c) */
static const char *const inotify_names[] = { "max_user_watches", "max_user_instances", "max_queued_events" };

static long sysctl_inotify(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int v = inotify_max[ip->arg];
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0)
        return -EINVAL;
    inotify_max[ip->arg] = v;
    return r;
}

/* /proc/sys/kernel/sysrq: the mask for the keyboard's and serial's SysRq */
static long sysctl_sysrq(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    return sysctl_int(&sysrq_mask, off, buf, n, write);
}

/* /proc/sys/kernel/zerowatch: the zero page watched (mm/uvm.c; ticket 0109) */
static long sysctl_zerowatch(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    return sysctl_int(&zero_watch_on, off, buf, n, write);
}

/* /proc/sysrq-trigger (root: 0200): a write's first byte is a SysRq key,
   whatever the mask */
static long sysrq_trigger(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip, (void)off;
    if (!write)
        return -EINVAL;
    if (n)
        sysrq_handle(((const char *)buf)[0], 0);
    return (long)n;
}

/* /proc/kprof (root: 0600): the kernel's sampling profiler (kprof.c):
   write '1' to clear and start, '0' to stop; read: the report (made at
   offset 0, read on from there) */
static long kprof_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    static char rep[CONFIG_KPROF_REPORT];  /* (the profile's: Makefile default 64 KiB) */
    static uint64_t replen;
    if (write) {
        if (n)
            kprof_set(((const char *)buf)[0] == '1');
        return (long)n;
    }
    if (off == 0) {
        replen = 0;
        for (int k = 0;; k++) {
            int m = kprof_line(k, rep + replen, (int)(sizeof rep - replen));
            if (m <= 0 || replen + (uint64_t)m >= sizeof rep)
                break;
            replen += (uint64_t)m;
        }
    }
    if (off >= replen)
        return 0;
    uint64_t m = replen - off < n ? replen - off : n;
    for (uint64_t i = 0; i < m; i++)
        ((char *)buf)[i] = rep[off + i];
    return (long)m;
}

/* /proc/kmsg (root: 0400): the log as syslog 2 reads it, consumed,
   waiting for more (systemd-nspawn binds its own over it) */
size_t klog_copy(char *dst, size_t n, int all);
long klog_wait(void);
static long kmsg_read(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip, (void)off;
    if (write)
        return -EINVAL;
    if (!capable(CAP_SYSLOG))
        return -EPERM;
    if (klog_wait() < 0)
        return -EINTR;
    return (long)klog_copy(buf, n, 0);
}

static long sysctl_aslr(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    return sysctl_int(&randomize_va_space, off, buf, n, write);
}

/* /proc/sys/kernel/idle_deep_us (Rainyday's): an idle CPU goes into a deep
   C-state when its idle spells last longer than this on average (proc.c;
   x86: MWAIT C3, where the CPU allows it); huge: never */
static long sysctl_idle_deep(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    long r = sysctl_int(&idle_deep_us, off, buf, n, write);
    if (idle_deep_us < 0)
        idle_deep_us = 0;
    return r;
}

/* /proc/sys/debug/probe (selftest.probe=1 only; uaccess.h): "smap ADDR",
   "smep ADDR", ADDR in hex; "smash": a kernel stack buffer overflows (the
   stack protector's panic), "doublefault": one, on a stack of its own
   (both end the boot: ticket 0030); "kmalloc N": one kmalloc in N finds no
   memory from here on, 0: as usual (0015) */
static long sysctl_probe(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (!write || off)
        return write ? -EINVAL : 0;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    const char *s = buf;
    if ((n >= 5 && memcmp(s, "smash", 5) == 0) || (n >= 11 && memcmp(s, "doublefault", 11) == 0)) {
        long r = arch_probe(s[1] == 'm' ? 2 : 3, 0);
        return r < 0 ? r : (long)n;
    }
    if (n > 8 && n < 18 && memcmp(s, "kmalloc ", 8) == 0) {
        uint32_t v = 0;
        for (uint64_t k = 8; k < n && s[k] != '\n'; k++) {
            if (s[k] < '0' || s[k] > '9')
                return -EINVAL;
            v = v * 10 + (uint32_t)(s[k] - '0');
        }
        kmalloc_fail = v;
        return (long)n;
    }
    if (n < 6 || (memcmp(s, "smap ", 5) != 0 && memcmp(s, "smep ", 5) != 0))
        return -EINVAL;
    uint64_t va = 0;
    uint64_t i = 5;
    if (i + 2 <= n && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X'))
        i += 2;
    uint64_t digits = i;
    for (; i < n && i < digits + 16; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        va = va * 16 + (uint64_t)d;
    }
    if (i == digits || (i < n && s[i] != '\n'))
        return -EINVAL;
    long r = arch_probe(s[2] == 'e', va);   /* (smEp, smAp) */
    return r < 0 ? r : (long)n;
}

/* /proc/sys/fs/protected_hardlinks (arg 0), protected_symlinks (1): 0 or
   1; protected_fifos (2), protected_regular (3): 0 to 2 */
/* /proc/sys/fs/nr_open (arg 0): RLIMIT_NOFILE's ceiling, at most the
   descriptor table's NFILE (more: EINVAL, as Linux's beyond its own
   bound; systemd's bump steps down on EINVAL). file-max (1): kept and
   shown, no limit of its own here (there is no system-wide file table). */
int sysctl_nr_open = NFILE;
static uint64_t sysctl_file_max = 9223372036854775807ull;

static long sysctl_fsnum(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    char t[24];
    if (write) {
        const char *s = buf;
        uint64_t v = 0, k = 0;
        if (off != 0)
            return -EINVAL;
        while (k < n && s[k] >= '0' && s[k] <= '9') {
            if (v > 922337203685477580ull)
                return -EINVAL;
            v = v * 10 + (uint64_t)(s[k++] - '0');
        }
        while (k < n && (s[k] == '\n' || s[k] == ' '))
            k++;
        if (k == 0 || k != n)
            return -EINVAL;
        if (ip->arg == 0) {
            if (v < 64 || v > NFILE)
                return -EINVAL;
            sysctl_nr_open = (int)v;
        } else
            sysctl_file_max = v;
        return (long)n;
    }
    long len = ksnprintf(t, sizeof t, "%llu\n", ip->arg ? (unsigned long long)sysctl_file_max :
                                                       (unsigned long long)sysctl_nr_open);
    if (off >= (uint64_t)len)
        return 0;
    uint64_t k = (uint64_t)len - off < n ? (uint64_t)len - off : n;
    memcpy(buf, t + off, k);
    return (long)k;
}

static long sysctl_protected(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int *v = ip->arg == 3 ? &protected_regular : ip->arg == 2 ? &protected_fifos :
             ip->arg ? &protected_symlinks : &protected_hardlinks;
    char top = ip->arg >= 2 ? '2' : '1';
    if (write) {
        const char *s = buf;
        uint64_t k = n;
        while (k && (s[k - 1] == '\n' || s[k - 1] == ' '))
            k--;
        if (off != 0 || k != 1 || s[0] < '0' || s[0] > top)
            return -EINVAL;
        *v = s[0] - '0';
        return (long)n;
    }
    char text[4] = { (char)('0' + *v), '\n', 0, 0 };
    if (off >= 2)
        return 0;
    uint64_t k = 2 - off < n ? 2 - off : n;
    memcpy(buf, text + off, k);
    return (long)k;
}


/* /proc/sys/kernel/pid_max: where pids wrap (proc.c); root may set it,
   301 to 4194304 as Linux */
static long sysctl_pid_max(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = pid_max;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 301 || v > 4194304)
        return -EINVAL;
    pid_max = v;
    return r;
}

/* /proc/sys/fs/lease-break-time: how many seconds an opener waits for a
   lease's holder (fs/lock.c); root sets it */
static long sysctl_lease_time(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = lease_break_time(-1);
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0)
        return -EINVAL;
    lease_break_time(v);
    return r;
}

/* /proc/sys/kernel/threads-max: processes and threads together, at most
   the table's size; root may lower it (20 at least, as Linux) */
static long sysctl_threads_max(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = threads_max;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 20 || v > NPROC)
        return -EINVAL;
    threads_max = v;
    return r;
}

/* /proc/sys/user/max_user_namespaces: how many sandbox-only user
   namespaces may exist (0209, ns.c); 0 turns them off. Root writes it */
static long sysctl_max_userns(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = max_user_namespaces;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0 || v > 1 << 20)
        return -EINVAL;
    max_user_namespaces = v;
    return r;
}

/* /proc/sys/net/ipv4/ip_forward, conf/{all,default,lo}/forwarding: one
   switch here (netif's ip_forwarding: routing between the interfaces of
   the network namespace of whoever reads or writes it) */
static long sysctl_forwarding(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = net_nif()->ip_forwarding;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    net_nif()->ip_forwarding = v != 0;
    return r;
}

/* sysctls that are an int with a set of values: what the kernel does is
   what is taken; the others are EOPNOTSUPP ("what is taken is enforced").
   Those with one value say how Rainyday already is (no redirects taken,
   no source routes, syncookies when the half-open fill up, no bpf). */
extern int opt_panic;
static int sc_syncookies = 1, sc_no = 0, sc_bpf_off = 2;
static const struct {
    const char *path;
    int *v;
    uint32_t ok;                        /* the values taken: bit n for n (0..30); ~0: any */
} sc_ints[] = {
    { "sys/net/ipv4/tcp_syncookies", &sc_syncookies, 1u << 1 },
    { "sys/net/ipv4/tcp_rfc1337", &netif.tcp_rfc1337, 3 },
    { "sys/net/ipv4/tcp_sack", &netif.tcp_sack, 3 },
    { "sys/net/ipv4/tcp_dsack", &netif.tcp_dsack, 3 },
    { "sys/net/ipv4/tcp_early_retrans", &netif.tcp_early_retrans, 1u << 0 | 1u << 3 },
    { "sys/net/ipv4/conf/all/rp_filter", &netif.ip_rp_filter[0], 7 },
    { "sys/net/ipv4/conf/default/rp_filter", &netif.ip_rp_filter[1], 7 },
    { "sys/net/ipv4/conf/all/promote_secondaries", &netif.ip_promote[0], 3 },
    { "sys/net/ipv4/conf/default/promote_secondaries", &netif.ip_promote[1], 3 },
    { "sys/net/ipv4/conf/all/accept_redirects", &sc_no, 1 },
    { "sys/net/ipv4/conf/default/accept_redirects", &sc_no, 1 },
    { "sys/net/ipv4/conf/all/secure_redirects", &sc_no, 1 },
    { "sys/net/ipv4/conf/default/secure_redirects", &sc_no, 1 },
    { "sys/net/ipv4/conf/all/accept_source_route", &sc_no, 1 },
    { "sys/net/ipv4/conf/default/accept_source_route", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/forwarding", &sc_no, 1 },
    { "sys/net/ipv6/conf/default/forwarding", &sc_no, 1 },
    { "sys/net/ipv6/conf/lo/forwarding", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/disable_ipv6", &sc_no, 1 },
    { "sys/net/ipv6/conf/default/disable_ipv6", &sc_no, 1 },
    { "sys/net/ipv6/conf/lo/disable_ipv6", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/accept_redirects", &sc_no, 1 },
    { "sys/net/ipv6/conf/default/accept_redirects", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/accept_source_route", &sc_no, 1 },
    { "sys/net/ipv6/conf/default/accept_source_route", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/use_tempaddr", &sc_no, 1 },        /* (no temporary addresses: RFC 8981 not done) */
    { "sys/net/ipv6/conf/default/use_tempaddr", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/proxy_ndp", &sc_no, 1 },
    { "sys/net/ipv6/conf/default/proxy_ndp", &sc_no, 1 },
    { "sys/net/ipv6/conf/all/addr_gen_mode", &sc_no, 1 },
    { "sys/kernel/panic", &opt_panic, ~0u },
    { "sys/kernel/unprivileged_bpf_disabled", &sc_bpf_off, 6 },    /* (no bpf(2) at all: disabled is true) */
};

static long sysctl_choice(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    unsigned i = (unsigned)ip->arg;
    int *at = sc_ints[i].v;
    for (int k = 0; k < 2; k++) {       /* (a namespace's own) */
        if (at == &netif.ip_rp_filter[k])
            at = &net_nif()->ip_rp_filter[k];
        else if (at == &netif.ip_promote[k])
            at = &net_nif()->ip_promote[k];
    }
    if (at == &netif.tcp_rfc1337)
        at = &net_nif()->tcp_rfc1337;
    if (at == &netif.tcp_sack)
        at = &net_nif()->tcp_sack;
    if (at == &netif.tcp_dsack)
        at = &net_nif()->tcp_dsack;
    if (at == &netif.tcp_early_retrans)
        at = &net_nif()->tcp_early_retrans;
    int v = *at;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    uint32_t ok = sc_ints[i].ok;
    if (ok != ~0u && (v < 0 || v > 30 || !(ok >> v & 1)))
        return v < 0 || v > 30 ? -EINVAL : -EOPNOTSUPP;
    if (sc_ints[i].v == &sc_bpf_off)
        return r;                       /* (1 and 2 both true; read back as 2: no way to turn it on) */
    *at = v;
    return r;
}

/* kernel.hotplug: the program the kernel runs at each of its uevents
   (proc.c's hotplug_event): an absolute path, or empty (none) */
static long sysctl_hotplug(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    if (!write) {
        uint64_t len = strlen(hotplug_path);
        char text[sizeof hotplug_path + 1];
        memcpy(text, hotplug_path, len);
        text[len++] = '\n';
        if (off >= len)
            return 0;
        if (n > len - off)
            n = len - off;
        memcpy(buf, text + off, n);
        return (long)n;
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (off || n >= sizeof hotplug_path)
        return -EINVAL;
    char p[sizeof hotplug_path];
    memcpy(p, buf, n);
    uint64_t k = n;
    while (k && (p[k - 1] == '\n' || p[k - 1] == ' '))
        k--;
    p[k] = 0;
    if (k && p[0] != '/')
        return -EINVAL;                 /* (an absolute path: there is no cwd to take it from) */
    for (uint64_t i = 0; i < k; i++)
        if (!p[i])
            return -EINVAL;
    memcpy(hotplug_path, p, k + 1);
    return (long)n;
}

/* ---- /proc/sys/net/ipv{4,6}/conf/NAME (ticket 0191): an interface's own
   settings, seen in its network namespace. Beside all, default and lo,
   which are files made at boot. ---- */
static const struct {
    const char *name;
    int conf;                           /* NC_*; -1: 0 and nothing else; -2: the namespace's forwarding */
    int max;
} dev_conf[2][16] = {
    { { "forwarding", -2, 1 }, { "rp_filter", NC_RP_FILTER, 2 }, { "route_localnet", NC_ROUTE_LOCALNET, 1 },
      { "arp_notify", NC_ARP_NOTIFY, 1 }, { "accept_redirects", -1, 0 }, { "secure_redirects", -1, 0 },
      { "accept_source_route", -1, 0 }, { "promote_secondaries", NC_PROMOTE, 1 } },
    { { "forwarding", -1, 0 }, { "disable_ipv6", NC_DISABLE6, 1 }, { "accept_ra", NC_ACCEPT_RA, 1 },
      { "autoconf", NC_AUTOCONF, 1 }, { "accept_dad", NC_ACCEPT_DAD, 1 }, { "accept_redirects", -1, 0 },
      { "accept_source_route", -1, 0 }, { "use_tempaddr", -1, 0 }, { "hop_limit", NC_HOP_LIMIT, 255 },
      { "proxy_ndp", -1, 0 }, { "addr_gen_mode", NC_ADDR_GEN, 1 } },
};

static long dev_conf_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int six = (int)(ip->arg >> 4 & 1), k = (int)(ip->arg & 15), c = dev_conf[six][k].conf;
    if (c == -2)
        return sysctl_forwarding(ip, off, buf, n, write);
    struct netdev *d = netdev_by_index((int)(ip->arg >> 5));
    if (!d)
        return -ENODEV;
    int v = c < 0 ? 0 : d->conf[c];
    if (c == NC_RP_FILTER && v == 0xFF)
        v = net_nif()->ip_rp_filter[1];
    if (c == NC_PROMOTE && v == 0xFF)
        v = net_nif()->ip_promote[1];
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (c == NC_HOP_LIMIT && (v < 1 || v > 255))
        return -EINVAL;
    if (c == NC_ADDR_GEN && (v < 0 || v > 3))
        return -EINVAL;                 /* (2, 3: secret addresses, RFC 7217 and random: not done) */
    if (v < 0 || v > dev_conf[six][k].max)
        return -EOPNOTSUPP;             /* (what is taken is done) */
    if (c == NC_DISABLE6)
        ip6_disable(d, v);
    else if (c == NC_ADDR_GEN)
        ip6_addr_gen(d, v);
    else if (c >= 0)
        d->conf[c] = (uint8_t)v;
    return r;
}

static const char *const conf_fixed[] = { "all", "default", "lo" };

static int conf_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    char nm[16];
    if (len == 0 || len > 15)
        return -ENOENT;
    memcpy(nm, name, len);
    nm[len] = 0;
    for (int i = 0; i < 3; i++)
        if (strcmp(nm, conf_fixed[i]) == 0) {
            for (struct dentry *e = dir->children; e; e = e->next)
                if (e->inode->arg == 0 && strcmp(e->name, nm) == 0) {
                    *out = e->inode;
                    return 0;
                }
            return -ENOENT;
        }
    struct netdev *d = netdev_by_name(nm);
    if (!d)
        return -ENOENT;
    int six = dir->arg != 0;
    /* one directory an index, whatever it is called now */
    struct inode *ip = dynlink(dir, "dev", 3, 0x28000000 + ((uint64_t)six << 12) + (uint64_t)d->index);
    if (!ip)
        return -ENOMEM;
    if (!ip->arg) {
        ip->mode = S_IFDIR | 0555;
        ip->parent = dir;
        ip->arg = d->index;
        for (int k = 0; k < 16 && dev_conf[six][k].name; k++) {
            struct inode *f = dynlink(ip, dev_conf[six][k].name, strlen(dev_conf[six][k].name),
                                      ip->ino + ((uint64_t)(k + 1) << 16));
            if (f) {
                f->mode = S_IFREG | 0644;
                f->rw = dev_conf_rw;
                f->arg = d->index << 5 | six << 4 | k;
            }
        }
    }
    *out = ip;
    return 0;
}

static int conf_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    *mode = S_IFDIR;
    if (index < 3) {
        ksnprintf(name, n, "%s", conf_fixed[index]);
        *ino = dir->ino + 1 + index;
        return 0;
    }
    index -= 3;
    for (int i = 0; i < NETDEV_MAX; i++)
        if (netdev_here(&netdevs[i]) && index-- == 0) {
            ksnprintf(name, n, "%s", netdevs[i].name);
            *ino = 0x28000000 + ((uint64_t)(dir->arg != 0) << 12) + (uint64_t)netdevs[i].index;
            return 0;
        }
    return -1;
}

/* "LO HI" (or a tab between), read or written */
static long sysctl_pair(uint32_t v[2], uint64_t off, void *buf, uint64_t n, int write)
{
    char text[32];
    if (!write) {
        long len = ksnprintf(text, sizeof text, "%u\t%u\n", v[0], v[1]);
        if (off >= (uint64_t)len)
            return 0;
        if (n > (uint64_t)len - off)
            n = (uint64_t)len - off;
        memcpy(buf, text + off, n);
        return (long)n;
    }
    if (off || n >= sizeof text)
        return -EINVAL;
    memcpy(text, buf, n);
    text[n] = 0;
    const char *s = text;
    for (int k = 0; k < 2; k++) {
        uint64_t x = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s < '0' || *s > '9')
            return -EINVAL;
        while (*s >= '0' && *s <= '9' && x <= 0xFFFFFFFFu)
            x = x * 10 + (uint64_t)(*s++ - '0');
        if (x > 0xFFFFFFFEu)
            return -EINVAL;
        v[k] = (uint32_t)x;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n')
        s++;
    return *s ? -EINVAL : (long)n;
}

/* net.ipv4.ping_group_range (socket.c's ping_group_ok) and, arg 1,
   ip_local_port_range (ephemeral_port): none of it below ip_unprivileged_port_start, as Linux */
static long sysctl_ranges(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct netif *f = net_nif();
    uint32_t v[2] = { ip->arg ? (uint32_t)f->port_lo : f->ping_group_lo, ip->arg ? (uint32_t)f->port_hi : f->ping_group_hi };
    long r = sysctl_pair(v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (!ip->arg) {
        f->ping_group_lo = v[0], f->ping_group_hi = v[1];
        return r;
    }
    if (v[0] < 1 || v[1] > 65535 || v[0] > v[1] || v[0] < (uint32_t)f->port_free)
        return -EINVAL;
    f->port_lo = (int)v[0], f->port_hi = (int)v[1];
    return r;
}

/* a network namespace's other numbers, each with its bounds */
static const struct {
    const char *path;
    uint32_t at;
    int lo, hi;
} net_ints[] = {
    { "sys/net/ipv4/ip_unprivileged_port_start", __builtin_offsetof(struct netif, port_free), 0, 65535 },
    { "sys/net/ipv4/tcp_keepalive_time", __builtin_offsetof(struct netif, keepalive[0]), 1, 0x7FFFFFFF / HZ },
    { "sys/net/ipv4/tcp_keepalive_intvl", __builtin_offsetof(struct netif, keepalive[1]), 1, 0x7FFFFFFF / HZ },
    { "sys/net/ipv4/tcp_keepalive_probes", __builtin_offsetof(struct netif, keepalive[2]), 1, 255 },
    { "sys/net/ipv6/conf/all/hop_limit", __builtin_offsetof(struct netif, hlim6[0]), 1, 255 },
    { "sys/net/ipv6/conf/default/hop_limit", __builtin_offsetof(struct netif, hlim6[1]), 1, 255 },
    { "sys/net/ipv6/conf/lo/hop_limit", __builtin_offsetof(struct netif, hlim6[2]), 1, 255 },
    { "sys/net/ipv6/conf/default/addr_gen_mode", __builtin_offsetof(struct netif, addr_gen6), 0, 1 },
    { "sys/net/core/somaxconn", __builtin_offsetof(struct netif, somaxconn), 1, SOMAXCONN_MAX },
};

static long sysctl_net_int(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    unsigned i = (unsigned)ip->arg;
    struct netif *f = net_nif();
    int *at = (int *)((char *)f + net_ints[i].at), v = *at;
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if ((at == &f->somaxconn && v > net_ints[i].hi) || (at == &f->addr_gen6 && (v == 2 || v == 3)))
        return -EOPNOTSUPP;             /* (Linux takes more: not done here) */
    if (v < net_ints[i].lo || v > net_ints[i].hi || (at == &f->port_free && v > f->port_lo))
        return -EINVAL;
    *at = v;
    return r;
}

static long sysctl_mqueue(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int v = *mqueue_limit((int)ip->arg);
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (!mqueue_limit_ok((int)ip->arg, v))
        return -EINVAL;
    *mqueue_limit((int)ip->arg) = v;
    return r;
}

static long gen_ostype(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "Linux\n");
}

/* /proc/sys/fs/pipe-max-size: what an unprivileged F_SETPIPE_SZ gives at
   most, and its new pipes' size if smaller (fs/pipe.c); root sets it */
static long sysctl_pipe_max(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip;
    int v = (int)pipe_max_size(-1);
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0)
        return -EINVAL;
    long m = pipe_max_size(v);
    return m < 0 ? m : r;
}

/* /proc/sys/fs/pipe-user-pages-soft (arg 0), -hard (1): root sets them
   (fs/pipe.c holds a user's pipes to them) */
static long sysctl_pipe_pages(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    int v = (int)pipe_user_pages((int)ip->arg, -1);
    long r = sysctl_int(&v, off, buf, n, write);
    if (r < 0 || !write)
        return r;
    if (v < 0)
        return -EINVAL;
    pipe_user_pages((int)ip->arg, v);
    return r;
}

static long gen_sysvipc(struct inode *ip, char *buf, size_t n)
{
    return ipc_proc((int)ip->arg, buf, n);
}

static long sysctl_ipc_limit(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    return ipc_sysctl_rw((int)ip->arg, off, buf, n, write);
}

static long gen_ipc_limit(struct inode *ip, char *buf, size_t n)
{
    return ipc_sysctl((int)ip->arg, buf, n);
}

/* /proc/sys/kernel/osrelease (0), version (1): uname's release and version */
static long gen_osrelease(struct inode *ip, char *buf, size_t n)
{
    return ksnprintf(buf, n, "%s\n", ip->arg ? "#1 Rainyday" : "6.0.0-rainyday");
}

/* /proc/sys/kernel/tainted: 0, nothing taints this kernel (no modules, no
   forced loads; a kernel warning is a panic here). Tests (LTP's) read it
   before and after to see a warning */
static long gen_tainted(struct inode *ip, char *buf, size_t n)
{
    (void)ip;
    return ksnprintf(buf, n, "0\n");
}

static int add_entries(struct proc *p);
static void remove_entries(int pid);

void procfs_init(void)
{
    struct inode *ip;
    mkgen("meminfo", S_IFREG | 0444, gen_meminfo, 0);
    if (SWAP) {                         /* (systemd polls it: POLLPRI at each swapon, swapoff) */
        struct inode *sw = mkgen("swaps", S_IFREG | 0444, gen_swaps, 0);
        if (sw)
            sw->changes = &swap_changes;
        mkgen("vmstat", S_IFREG | 0444, gen_vmstat, 0);
    }
    mkgen("uptime", S_IFREG | 0444, gen_uptime, 0);
    mkgen("loadavg", S_IFREG | 0444, gen_loadavg, 0);
    fs_create(fs_ipath(mount_procroot()), "pressure", S_IFDIR | 0555, &ip);
    /* (0666 as Linux: anyone may set a trigger, with a window in whole 2 s
       without CAP_SYS_RESOURCE) */
    for (int r = 0; r < PSI_RES; r++) {
        static const char *const pn[PSI_RES] = { "pressure/cpu", "pressure/memory", "pressure/io" };
        struct inode *pi = mkgen(pn[r], S_IFREG | 0666, gen_pressure, r);
        if (pi)
            pi->psi_res = (uint8_t)(r + 1);
    }
    mkgen("version", S_IFREG | 0444, gen_version, 0);
    mkgen("cmdline", S_IFREG | 0444, gen_cmdline, 0);
    mkgen("mounts", S_IFLNK | 0777, gen_mounts_link, 0);
    mkgen("locks", S_IFREG | 0444, gen_locks, 0);
    if (keys_on()) {
        mkgen("keys", S_IFREG | 0444, gen_keys, 0);
        mkgen("key-users", S_IFREG | 0444, gen_key_users, 0);
    }
    mkgen("partitions", S_IFREG | 0444, gen_partitions, 0);
    fs_create(fs_ipath(mount_procroot()), "net", S_IFDIR | 0555, &ip);
    mkgen("net/dev", S_IFREG | 0444, gen_net_dev, 0);
    mkgen("net/route", S_IFREG | 0444, gen_net_route, 0);
    mkgen("net/arp", S_IFREG | 0444, gen_net_arp, 0);
    mkgen("net/tcp", S_IFREG | 0444, gen_net_tcp, 0);
    mkgen("net/udp", S_IFREG | 0444, gen_net_udp, 0);
    mkgen("net/unix", S_IFREG | 0444, gen_net_unix, 0);
    mkgen("net/tcp6", S_IFREG | 0444, gen_net_tcp6, 0);
    mkgen("net/udp6", S_IFREG | 0444, gen_net_udp6, 0);
    mkgen("net/if_inet6", S_IFREG | 0444, gen_net_if_inet6, 0);
    mkgen("net/raw", S_IFREG | 0444, gen_net_none, 0);
    mkgen("net/raw6", S_IFREG | 0444, gen_net_none, 0);
    mkgen("filesystems", S_IFREG | 0444, gen_filesystems, 0);
    mkgen("devices", S_IFREG | 0444, gen_devices, 0);
    fs_create(fs_ipath(mount_procroot()), "bus", S_IFDIR | 0555, &ip);
    fs_create(fs_ipath(mount_procroot()), "bus/input", S_IFDIR | 0555, &ip);
    mkgen("bus/input/devices", S_IFREG | 0444, gen_input_devices, 0);
    mkgen("cpuinfo", S_IFREG | 0444, gen_cpuinfo, 0);
    mkgen("stat", S_IFREG | 0444, gen_stat, 0);
    mkgen("interrupts", S_IFREG | 0444, gen_interrupts, 0);
    mkgen("self", S_IFLNK | 0777, gen_self, 0);
    mkgen("thread-self", S_IFLNK | 0777, gen_thread_self, 0);
    fs_create(fs_ipath(mount_procroot()), "sys", S_IFDIR | 0555, &ip);
    sysdir = ip;
    fs_create(fs_ipath(mount_procroot()), "sys/kernel", S_IFDIR | 0555, &ip);
    mkgen("sys/kernel/cap_last_cap", S_IFREG | 0444, gen_cap_last_cap, 0);
    mkgen("sys/kernel/overflowuid", S_IFREG | 0444, gen_overflow, 0);
    mkgen("sys/kernel/overflowgid", S_IFREG | 0444, gen_overflow, 0);
    fs_create(fs_ipath(mount_procroot()), "sys/kernel/random", S_IFDIR | 0555, &ip);
    mkgen("sys/kernel/random/boot_id", S_IFREG | 0444, gen_random, 0);
    mkgen("sys/kernel/random/uuid", S_IFREG | 0444, gen_random, 1);
    mkgen("sys/kernel/random/entropy_avail", S_IFREG | 0444, gen_random, 2);
    mkgen("sys/kernel/random/poolsize", S_IFREG | 0444, gen_random, 3);
    mkgen("sys/kernel/random/urandom_min_reseed_secs", S_IFREG | 0444, gen_random, 4);
    mkgen("sys/kernel/random/write_wakeup_threshold", S_IFREG | 0444, gen_random, 5);
    mkgen("sys/kernel/ngroups_max", S_IFREG | 0444, gen_ngroups_max, 0);
    fs_create(fs_ipath(mount_procroot()), "sys/vm", S_IFDIR | 0555, &ip);   /* (its files were not made without it, till 01-02) */
    if (fs_create(fs_ipath(mount_procroot()), "sys/vm/max_map_count", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_max_map_count;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/pid_max", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_pid_max;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/threads-max", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_threads_max;
    if (SANDBOX_NS) {                   /* (0209) */
        fs_create(fs_ipath(mount_procroot()), "sys/user", S_IFDIR | 0555, &ip);
        if (fs_create(fs_ipath(mount_procroot()), "sys/user/max_user_namespaces", S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_max_userns;
    }
    {
        static const char *const fw[] = { "sys/net", "sys/net/ipv4", "sys/net/ipv4/conf",
                                          "sys/net/ipv4/conf/all", "sys/net/ipv4/conf/default",
                                          "sys/net/ipv4/conf/lo" };
        struct inode *d;
        for (unsigned i = 0; i < sizeof fw / sizeof fw[0]; i++)
            fs_create(fs_ipath(mount_procroot()), fw[i], S_IFDIR | 0555, &d);
        static const char *const ff[] = { "sys/net/ipv4/ip_forward", "sys/net/ipv4/conf/all/forwarding",
                                          "sys/net/ipv4/conf/default/forwarding", "sys/net/ipv4/conf/lo/forwarding" };
        for (unsigned i = 0; i < sizeof ff / sizeof ff[0]; i++)
            if (fs_create(fs_ipath(mount_procroot()), ff[i], S_IFREG | 0644, &ip) == 0)
                ip->rw = sysctl_forwarding;
        if (fs_lookup(fs_ipath(mount_procroot()), "sys/net/ipv4/conf", &d) == 0)
            d->dyn_lookup = conf_lookup, d->dyn_list = conf_list, d->arg = 0;
        /* IPv6 (0165): no forwarding, and always on: both 0, and nothing else taken (sc_ints) */
        static const char *const f6[] = { "sys/net/ipv6", "sys/net/ipv6/conf", "sys/net/ipv6/conf/all",
                                          "sys/net/ipv6/conf/default", "sys/net/ipv6/conf/lo" };
        for (unsigned i = 0; i < sizeof f6 / sizeof f6[0]; i++)
            fs_create(fs_ipath(mount_procroot()), f6[i], S_IFDIR | 0555, &d);
        if (fs_lookup(fs_ipath(mount_procroot()), "sys/net/ipv6/conf", &d) == 0)
            d->dyn_lookup = conf_lookup, d->dyn_list = conf_list, d->arg = 1;
    }
    for (unsigned i = 0; i < sizeof sc_ints / sizeof sc_ints[0]; i++)
        if (fs_create(fs_ipath(mount_procroot()), sc_ints[i].path, S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_choice, ip->arg = (int)i;
    static const char *const core[] = { "sys/kernel/core_pattern", "sys/kernel/core_uses_pid", "sys/kernel/core_pipe_limit" };
    for (int i = 0; COREDUMP && i < 3; i++)
        if (fs_create(fs_ipath(mount_procroot()), core[i], S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_core, ip->arg = i;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/hotplug", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_hotplug;
    if (fs_create(fs_ipath(mount_procroot()), "sys/net/ipv4/ping_group_range", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_ranges;
    if (fs_create(fs_ipath(mount_procroot()), "sys/net/ipv4/ip_local_port_range", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_ranges, ip->arg = 1;
    fs_create(fs_ipath(mount_procroot()), "sys/net/core", S_IFDIR | 0555, &ip);
    for (unsigned i = 0; i < sizeof net_ints / sizeof net_ints[0]; i++)
        if (fs_create(fs_ipath(mount_procroot()), net_ints[i].path, S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_net_int, ip->arg = (int)i;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/randomize_va_space", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_aslr;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/idle_deep_us", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_idle_deep;
    mkgen("sys/kernel/ostype", S_IFREG | 0444, gen_ostype, 0);
    mkgen("sys/kernel/tainted", S_IFREG | 0444, gen_tainted, 0);
    mkgen("sys/kernel/osrelease", S_IFREG | 0444, gen_osrelease, 0);
    {
        static const char *const ipcs[] = { "shmmax", "shmmni", "shmall", "msgmax", "msgmnb", "msgmni", "sem" };
        for (int i = 0; i < 7; i++) {
            char path[32];
            ksnprintf(path, sizeof path, "sys/kernel/%s", ipcs[i]);
            if (i == 6)                 /* (sem: read only, its four numbers fixed) */
                mkgen(path, S_IFREG | 0444, gen_ipc_limit, i);
            else if (fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) == 0)
                ip->rw = sysctl_ipc_limit, ip->arg = i;
        }
        fs_create(fs_ipath(mount_procroot()), "sysvipc", S_IFDIR | 0555, &ip);
        mkgen("sysvipc/shm", S_IFREG | 0444, gen_sysvipc, 0);
        mkgen("sysvipc/msg", S_IFREG | 0444, gen_sysvipc, 1);
        mkgen("sysvipc/sem", S_IFREG | 0444, gen_sysvipc, 2);
    }
    mkgen("sys/kernel/version", S_IFREG | 0444, gen_osrelease, 1);
    if (keys_on() && fs_create(fs_ipath(mount_procroot()), "sys/kernel/keys", S_IFDIR | 0555, &ip) == 0) {
        static const char *const kl[4] = { "sys/kernel/keys/maxkeys", "sys/kernel/keys/maxbytes",
                                           "sys/kernel/keys/root_maxkeys", "sys/kernel/keys/root_maxbytes" };
        for (int i = 0; i < 4; i++)
            if (fs_create(fs_ipath(mount_procroot()), kl[i], S_IFREG | 0644, &ip) == 0) {
                ip->rw = sysctl_key_limit;
                ip->arg = i;
            }
    }
    if (selftest_probe && fs_create(fs_ipath(mount_procroot()), "sys/debug", S_IFDIR | 0555, &ip) == 0 &&
        fs_create(fs_ipath(mount_procroot()), "sys/debug/probe", S_IFREG | 0200, &ip) == 0)
        ip->rw = sysctl_probe;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/sysrq", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_sysrq;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/zerowatch", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_zerowatch;
    if (fs_create(fs_ipath(mount_procroot()), "kprof", S_IFREG | 0600, &ip) == 0)
        ip->rw = kprof_rw;
    if (fs_create(fs_ipath(mount_procroot()), "sysrq-trigger", S_IFREG | 0200, &ip) == 0)
        ip->rw = sysrq_trigger;
    if (fs_create(fs_ipath(mount_procroot()), "kmsg", S_IFREG | 0400, &ip) == 0)
        ip->rw = kmsg_read;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/hostname", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_utsname, ip->arg = 0, ip->changes = &uts_changes;
    if (fs_create(fs_ipath(mount_procroot()), "sys/kernel/domainname", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_utsname, ip->arg = 1, ip->changes = &uts_changes;
    fs_create(fs_ipath(mount_procroot()), "sys/fs", S_IFDIR | 0555, &ip);
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/pipe-max-size", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_pipe_max;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/pipe-user-pages-soft", S_IFREG | 0644, &ip) == 0) {
        ip->rw = sysctl_pipe_pages;
        ip->arg = 0;
    }
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/lease-break-time", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_lease_time;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/pipe-user-pages-hard", S_IFREG | 0644, &ip) == 0) {
        ip->rw = sysctl_pipe_pages;
        ip->arg = 1;
    }
    fs_create(fs_ipath(mount_procroot()), "sys/fs/mqueue", S_IFDIR | 0555, &ip);
    fs_create(fs_ipath(mount_procroot()), "sys/fs/inotify", S_IFDIR | 0555, &ip);
    inotify_defaults();
    for (int i = 0; i < 3; i++) {
        char path[64];
        ksnprintf(path, sizeof path, "sys/fs/inotify/%s", inotify_names[i]);
        if (fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_inotify, ip->arg = i;
    }
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/nr_open", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_fsnum, ip->arg = 0;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/file-max", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_fsnum, ip->arg = 1;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/protected_hardlinks", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_protected, ip->arg = 0;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/protected_symlinks", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_protected, ip->arg = 1;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/protected_fifos", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_protected, ip->arg = 2;
    if (fs_create(fs_ipath(mount_procroot()), "sys/fs/protected_regular", S_IFREG | 0644, &ip) == 0)
        ip->rw = sysctl_protected, ip->arg = 3;
    static const char *const mq[] = { "msg_max", "msgsize_max", "queues_max", "msg_default",
                                      "msgsize_default" };
    for (int i = 0; i < 5; i++) {
        char path[64];
        ksnprintf(path, sizeof path, "sys/fs/mqueue/%s", mq[i]);
        if (fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) == 0)
            ip->rw = sysctl_mqueue, ip->arg = i;
    }
    if (fs_lookup(fs_ipath(fs_rootfs()), "etc", &ip) == 0)
        fs_symlink(fs_ipath(fs_rootfs()), "etc/mtab", "/proc/mounts");
}

static const char *const pid_files[] = { "stat", "statm", "status", "cmdline", "comm", "maps",
                                         "limits", "exe", "cwd", "mem", "auxv", "mounts", "mountinfo",
                                         "pagemap", "environ", "cgroup", "oom_score_adj",
                                         "uid_map", "gid_map", "setgroups", "root", "timens_offsets", "coredump_filter" };
#define MEM_FILE 9
#define AUXV_FILE 10
#define MOUNTS_FILE 11
#define PAGEMAP_FILE 13
#define ENVIRON_FILE 14
#define CGROUP_FILE 15
#define OOM_ADJ_FILE 16
#define UID_MAP_FILE 17                 /* uid_map, gid_map, setgroups */
#define ROOT_FILE 20
#define TIMENS_FILE 21
#define CORE_FILTER_FILE 22

/* /proc/<pid>/cgroup: its place in the cgroup v2 hierarchy */
static long gen_pid_cgroup(struct inode *ip, char *buf, size_t n)
{
    struct proc *p = proc_find(ip->arg);
    return p ? cgroup_describe(p, buf, n) : -ESRCH;
}

/* /proc/<pid>/mem: the process's memory, at the offset that is its address,
   for those who may trace it; writes go through as a debugger's do (to
   read-only text too). Nothing there: EIO. Read and written through the
   open file (procfs_mem_rw), which holds the memory: by the inode alone
   (sendfile, a loop device) nothing. */
static long pid_mem(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip, (void)off, (void)buf, (void)write;
    return n ? -EIO : 0;
}

/* an open of a /proc file that is a window (inode->rw): /proc/<pid>/mem is
   checked here, once, as the opener, and bound to the memory the process
   has now (Linux's mem_open). The descriptor passed on to a set-user-id
   program, or kept across the process's exec of one, reaches only that
   memory: never the new image's (mempodipper). */
static long pid_pagemap(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);

/* a sysctl (a file under /proc/sys) with no write permission: opened for
   writing, EACCES, root's open too (Linux's sysctl_perm: the mode, not the
   capabilities, decides; it was EIO at the write, or at the close) */
int procfs_sysctl_ro(struct inode *ip)
{
    if (!sysdir || (ip->mode & S_IFMT) != S_IFREG || (ip->mode & 0222) || ip->ops)
        return 0;
    for (struct inode *d = ip->dparent; d; d = d->parent == d ? 0 : d->parent)
        if (d == sysdir)
            return 1;
    return 0;
}

int procfs_open(struct file *f)
{
    if (f->inode->rw == pid_pagemap) {
        f->pagemap = capable(CAP_SYS_ADMIN) ? 2 : 1;
        return 0;
    }
    if (f->inode->rw != pid_mem)
        return 0;
    struct proc *q = proc_find(f->inode->arg);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return 0;                       /* (nothing bound: reads find nothing) */
    if (!ptrace_may_access_fs(q))
        return -EACCES;
    f->mm = mm_hold(q);
    return 0;
}

/* /proc/<pid>/mem's reads and writes: the bound memory, while a process
   still has it; after it exits or execs, nothing (0, as Linux) */
long procfs_mem_rw(struct file *f, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *q = 0;
    for (int i = 0; i < proc_hi && !q; i++)
        if (procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE && procs[i].mm == f->mm)
            q = &procs[i];
    if (!q)
        return 0;
    long done = 0;
    char *k = kmalloc(PAGE_SIZE);
    if (!k)
        return -ENOMEM;
    /* held across the copies (they may sleep): q exiting, or exec'ing,
       ends it (ticket 0023); f's own hold keeps the mm itself */
    struct mm *m = mm_hold(q);
    while ((uint64_t)done < n) {
        uint64_t chunk = n - (uint64_t)done < PAGE_SIZE ? n - (uint64_t)done : PAGE_SIZE;
        long r;
        if (write) {
            memcpy(k, (char *)buf + done, chunk);
            r = uvm_access(q, m, off + (uint64_t)done, k, chunk, 1, 1);
        } else {
            r = uvm_access(q, m, off + (uint64_t)done, k, chunk, 0, 1);
            if (r > 0)
                memcpy((char *)buf + done, k, (size_t)r);
        }
        if (r <= 0)
            break;
        done += r;
        if ((uint64_t)r < chunk)
            break;
    }
    mm_drop(m);
    kfree(k);
    return done ? done : n ? -EIO : 0;
}
/* /proc/<pid>/pagemap: 8 bytes per page of its address space, at the
   offset that is (address / 4096) * 8: bit 63 present, bit 56 mapped only
   there, bits 0-54 the frame number, which only CAP_SYS_ADMIN sees (as
   on Linux, judged at the open; a driver without an IOMMU finds its DMA
   addresses here) */
/* /proc/<pid>/oom_score_adj: -1000 (never chosen) to 1000; lower than it
   was set by a privileged writer only with CAP_SYS_RESOURCE, as Linux.
   Kept and inherited; Rainyday has no OOM killer to weigh it yet. */
/* /proc/PID/coredump_filter: which kinds of memory its core has (coredump.c),
   hexadecimal; written in any base C has */
static long pid_core_filter(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return -ESRCH;
    if (!write) {
        char t[16];
        if (!p->mm)
            return 0;
        uint64_t len = (uint64_t)ksnprintf(t, sizeof t, "%08x\n", CORE_FILTER ^ p->mm->core_filter);
        if (off >= len)
            return 0;
        n = n < len - off ? n : len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    const char *s = buf;
    uint64_t i = 0, v = 0;
    unsigned base = 10, digits = 0;
    if (n > 1 && s[0] == '0')
        base = (s[1] | 32) == 'x' ? 16 : 8, i = base == 16 ? 2 : 0;
    for (; i < n; i++, digits++) {
        unsigned d = s[i] >= '0' && s[i] <= '9' ? (unsigned)(s[i] - '0') : (s[i] | 32) >= 'a' && (s[i] | 32) <= 'f' ? (unsigned)((s[i] | 32) - 'a') + 10 : 99;
        if (d >= base)
            break;
        v = v * base + d;
        if (v > 0xFFFFFFFFu)
            return -ERANGE;
    }
    if (i < n && s[i] == '\n')
        i++;
    if (!digits || i != n)
        return -EINVAL;
    if (!p->mm)
        return -ESRCH;
    p->mm->core_filter = CORE_FILTER ^ ((unsigned)v & 0x1FF);
    return (long)n;
}

static long pid_oom_adj(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    if (!p)
        return -ESRCH;
    struct proc *l = proc_leader(p);
    if (!write) {
        char t[16];
        long len = ksnprintf(t, sizeof t, "%d\n", l->oom_score_adj);
        if (off >= (uint64_t)len)
            return 0;
        if (n > (uint64_t)len - off)
            n = (uint64_t)len - off;
        memcpy(buf, t + off, n);
        return (long)n;
    }
    const char *s = buf;
    uint64_t i = 0;
    int neg = 0, v = 0, digits = 0;
    while (i < n && s[i] == ' ')
        i++;
    if (i < n && (s[i] == '-' || s[i] == '+'))
        neg = s[i++] == '-';
    for (; i < n && s[i] >= '0' && s[i] <= '9' && v <= 1000; i++, digits++)
        v = v * 10 + (s[i] - '0');
    while (i < n && (s[i] == '\n' || s[i] == ' '))
        i++;
    if (!digits || (i != n && s[i]) || v > 1000)     /* (a NUL ends it, as on Linux: runc writes its padding too) */
        return -EINVAL;
    if (neg)
        v = -v;
    int priv = capable(CAP_SYS_RESOURCE);
    if (v < l->oom_score_adj_min && !priv)
        return -EACCES;
    l->oom_score_adj = (int16_t)v;
    if (priv)
        l->oom_score_adj_min = (int16_t)v;
    return (long)n;
}

/* /proc/<pid>/uid_map, gid_map, setgroups: its user namespace's (ns.c) */
static long pid_uid_map(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    return p ? userns_map_rw(p, 0, off, buf, n, write) : -ESRCH;
}

static long pid_gid_map(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    return p ? userns_map_rw(p, 1, off, buf, n, write) : -ESRCH;
}

/* /proc/<pid>/timens_offsets: the time namespace its children go in (ns.c) */
static long pid_timens_offsets(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    return p ? timens_offsets_rw(p, off, buf, n, write) : -ESRCH;
}

static long pid_setgroups(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    struct proc *p = proc_find(ip->arg);
    return p ? userns_map_rw(p, 2, off, buf, n, write) : -ESRCH;
}

static long pagemap_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write, int pfns)
{
    if (write)
        return -EINVAL;
    struct proc *q = proc_find(ip->arg);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return 0;
    if (!ptrace_may_access_fs(q))
        return -EACCES;
    if ((off | n) & 7)
        return -EINVAL;
    uint64_t *out = buf, done = 0;
    for (; done < n / 8; done++) {
        uint64_t va = (off / 8 + done) * PAGE_SIZE;
        if (va >= USER_TOP)
            break;
        uint64_t pa = uvm_lookup(q, va), e = 0, sv;
        if (pa) {
            pa = PAGE_ROUND_DOWN(pa);
            e = 1ULL << 63 | (frame_refs(pa) - frame_pins(pa) == 1 ? 1ULL << 56 : 0) | (pfns ? pa / PAGE_SIZE : 0);
        } else if (SWAP && swap_used && (sv = vm_get_soft(q->mm->pml4, va)))
            e = swap_pagemap(sv, pfns);         /* (out: bit 62, as Linux) */
        out[done] = e;
    }
    return (long)(done * 8);
}

static long pid_pagemap(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    return pagemap_rw(ip, off, buf, n, write, capable(CAP_SYS_ADMIN));
}

/* a read through an open pagemap: frame numbers if its opener could see
   them (Linux's pagemap_open: the opener's CAP_SYS_ADMIN, kept with the
   file), so a driver that opened it as root and then gave root up still
   finds its buffers' addresses (0064: X's buffers on a gated GPU with no
   IOMMU), and a descriptor passed down shows a lesser process nothing
   more than its opener saw */
long procfs_pagemap_rw(struct file *f, uint64_t off, void *buf, uint64_t n, int write)
{
    return pagemap_rw(f->inode, off, buf, n, write, f->pagemap == 2);
}

#define FIRST_LINK 7                    /* exe and cwd are symlinks */

int procfs_add(struct proc *p)
{
    cred_kernel(1);
    int r = add_entries(p);
    cred_kernel(0);
    procfs_owner(p);
    return r;
}

/* /proc/<pid> and what is in it belong to the process's effective ids */
/* /proc/<pid>'s owner: the process's effective ids, or root's while it is
   not dumpable (a setuid program, ids changed, PR_SET_DUMPABLE 0), as
   Linux's task_dump_owner: its files are then not its old user's to open */
static void dir_owner(int pid, uint32_t uid, uint32_t gid)
{
    struct inode *dir, *ip;
    if ((dir = pid_dir(pid)) != 0) {    /* (by its dentry: a thread's is there but not listed) */
        dir->uid = uid;
        dir->gid = gid;
        for (struct dentry *d = dir->children; d; d = d->next) {
            d->inode->uid = uid;
            d->inode->gid = gid;
        }
        if (fs_lookup(fs_ipath(dir), "fd", &ip) == 0)
            ip->uid = uid, ip->gid = gid;
        if (fs_lookup(fs_ipath(dir), "ns", &ip) == 0)
            ip->uid = uid, ip->gid = gid;
    }
}

/* the process's /proc/<pid>, and the thread's own /proc/<tid> (what
   /proc/self/task/<tid> is): a thread's had stayed root's, made before it
   had ids, so pthread_setname_np (its comm written) was EACCES for any
   program not root's (pipewire, wireplumber) */
void procfs_owner(struct proc *p)
{
    uint32_t uid = p->dumpable ? p->euid : 0, gid = p->dumpable ? p->egid : 0;
    cred_kernel(1);
    dir_owner(proc_leader(p)->pid, uid, gid);
    if (proc_leader(p) != p)
        dir_owner(p->pid, uid, gid);
    cred_kernel(0);
}

static int add_entries(struct proc *p)
{
    int bad = 0;                        /* one was not made: the rest no matter */
    char path[48];
    struct inode *ip;
    ksnprintf(path, sizeof path, "%d", p->pid);
    int r = fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0555, &ip);
    if (r == -EEXIST) {                 /* (a dead process's, left over: a clean one) */
        remove_entries(p->pid);
        r = fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0555, &ip);
    }
    if (r < 0)
        return r;
    ip->hidden = p->pid != p->tgid;
    long (*gens[])(struct inode *, char *, size_t) = {
        gen_pid_stat, gen_pid_statm, gen_pid_status, gen_pid_cmdline, gen_pid_comm,
        gen_pid_maps, gen_pid_limits, gen_pid_exe, gen_pid_cwd,
    };
    for (unsigned i = 0; i < sizeof pid_files / sizeof pid_files[0]; i++) {
        ksnprintf(path, sizeof path, "%d/%s", p->pid, pid_files[i]);
        if (i == MEM_FILE) {
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0600, &ip) < 0)) {
                ip->rw = pid_mem;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == AUXV_FILE) {
            bad |= !mkgen(path, S_IFREG | 0400, gen_pid_auxv, p->pid);
            continue;
        }
        if (i == ENVIRON_FILE) {
            bad |= !mkgen(path, S_IFREG | 0400, gen_pid_environ, p->pid);
            continue;
        }
        if (i == CORE_FILTER_FILE) {
            if (COREDUMP && !(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) < 0)) {
                ip->rw = pid_core_filter;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == OOM_ADJ_FILE) {
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) < 0)) {
                ip->rw = pid_oom_adj;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == ROOT_FILE) {
            bad |= !mkgen(path, S_IFLNK | 0777, gen_pid_root, p->pid);
            continue;
        }
        if (i == TIMENS_FILE) {
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) < 0)) {
                ip->rw = pid_timens_offsets;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i >= UID_MAP_FILE) {
            static long (*const maps[])(struct inode *, uint64_t, void *, uint64_t, int) = {
                pid_uid_map, pid_gid_map, pid_setgroups,
            };
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) < 0)) {
                ip->rw = maps[i - UID_MAP_FILE];
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == 4) {                   /* comm */
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0644, &ip) < 0)) {
                ip->rw = pid_comm;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == PAGEMAP_FILE) {
            if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFREG | 0400, &ip) < 0)) {
                ip->rw = pid_pagemap;
                ip->arg = p->pid;
            }
            continue;
        }
        if (i == CGROUP_FILE) {
            bad |= !mkgen(path, S_IFREG | 0444, gen_pid_cgroup, p->pid);
            continue;
        }
        if (i >= MOUNTS_FILE) {         /* (a change of the mounts is told: libmount's monitor) */
            struct inode *mi = mkgen(path, S_IFREG | 0444, i == MOUNTS_FILE ? gen_mounts : gen_mountinfo, p->pid);
            if (mi)
                mi->changes = &mount_changes;
            bad |= !mi;
            continue;
        }
        struct inode *g = mkgen(path, (i >= FIRST_LINK ? S_IFLNK | 0777 : S_IFREG | 0444), gens[i], p->pid);
        if (g && gens[i] == gen_pid_exe)
            g->magic = exe_magic;
        bad |= !g;
    }
    ksnprintf(path, sizeof path, "%d/smaps", p->pid);
    bad |= !mkgen(path, S_IFREG | 0444, gen_pid_smaps, p->pid);
    ksnprintf(path, sizeof path, "%d/smaps_rollup", p->pid);
    bad |= !mkgen(path, S_IFREG | 0444, gen_pid_smaps_rollup, p->pid);
    ksnprintf(path, sizeof path, "%d/fd", p->pid);
    if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0500, &ip) < 0)) {
        ip->dyn_lookup = fd_lookup;
        ip->dyn_list = fd_list;
        ip->dyn_next = fd_next;
        ip->arg = p->pid;
    }
    ksnprintf(path, sizeof path, "%d/fdinfo", p->pid);
    if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0500, &ip) < 0)) {
        ip->dyn_lookup = fdinfo_lookup;
        ip->dyn_list = fdinfo_list;
        ip->dyn_next = fdinfo_next;
        ip->arg = p->pid;
    }
    ksnprintf(path, sizeof path, "%d/task", p->pid);
    if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0555, &ip) < 0)) {
        ip->dyn_lookup = task_lookup;
        ip->dyn_list = task_list;
        ip->dyn_next = task_next;
        ip->dyn_nlink = task_nlink;
        ip->arg = p->tgid;
    }
    ksnprintf(path, sizeof path, "%d/ns", p->pid);
    if (!(bad |= fs_create(fs_ipath(mount_procroot()), path, S_IFDIR | 0511, &ip) < 0)) {
        ip->dyn_lookup = ns_lookup;
        ip->dyn_list = ns_list;
        ip->arg = p->pid;
    }
    return bad ? -ENOMEM : 0;
}

/* /proc/<pid> goes. Its files and directories go as any do (fs_unlink,
   fs_rmdir): what is held or some process is in, once it is not */
void procfs_remove(int pid)
{
    cred_kernel(1);
    remove_entries(pid);
    cred_kernel(0);
}

static void remove_entries(int pid)
{
    char path[48];
    struct inode *dir;
    ksnprintf(path, sizeof path, "%d", pid);
    if (fs_lookup(fs_ipath(mount_procroot()), path, &dir) < 0 || (dir->mode & S_IFMT) != S_IFDIR)
        return;
    /* whatever is in it (only what add_entries made can be) */
    struct dentry *d;
    while ((d = dir->children)) {
        struct inode *ip = d->inode;
        ksnprintf(path, sizeof path, "%d/%s", pid, d->name);
        if ((ip->mode & S_IFMT) == S_IFDIR) {
            if (ip->dyn_lookup)
                dynlinks_drop(ip);
            fs_rmdir(fs_ipath(mount_procroot()), path);
        } else {
            fs_unlink(fs_ipath(mount_procroot()), path);
        }
        if (dir->children == d)
            break;                      /* (could not go: the directory stays) */
    }
    ksnprintf(path, sizeof path, "%d", pid);
    fs_rmdir(fs_ipath(mount_procroot()), path);
}

/* net's sysctls: CAP_NET_ADMIN has the owner's rights, whoever it runs as
   (Linux's net_ctl_permissions; systemd-networkd is not root) */
int procfs_net_sysctl(struct inode *ip)
{
    return ip->rw && (ip->rw == sysctl_forwarding || ip->rw == dev_conf_rw || ip->rw == sysctl_ranges || ip->rw == sysctl_net_int ||
                      (ip->rw == sysctl_choice && strncmp(sc_ints[ip->arg].path, "sys/net/", 8) == 0));
}

/* /proc/<pid>/fd of the caller's own process: its to search though the
   directory is root's while the process is not dumpable (Linux's
   proc_fd_permission); and a comm file of one of its threads, its to
   read and write whoever owns that thread (Linux's
   proc_tid_comm_permission: pthread_setname_np in a non-dumpable
   process, or on a thread that changed its ids) */
int procfs_own_fd_dir(struct inode *ip)
{
    if ((ip->dyn_lookup != fd_lookup && ip->rw != pid_comm) || !current)
        return 0;
    struct proc *p = proc_find(ip->arg);
    return p && p->tgid == current->tgid;
}
