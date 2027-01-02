/* Rainyday: the smaller file and process calls. close_range, openat2 and its
   resolve flags, fchmodat2, creat, utime, the old getdents, readahead,
   fadvise, sync_file_range, sendmmsg/recvmmsg, kcmp, get_robust_list and
   robust mutexes whose owner dies (a thread, and a process sharing one),
   renameat and linkat between two directory descriptors, /proc/self/environ.
   Prints "misctest: ok".   misctest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <net/if.h>
#include <sys/sysinfo.h>
#include <linux/rtnetlink.h>
#include <linux/netlink.h>
#include <poll.h>
#include <signal.h>
#include <fcntl.h>
#include <linux/kcmp.h>
#include <linux/openat2.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sched.h>
#include <grp.h>
#include <unistd.h>
#include <time.h>
#include <utime.h>
#include <termios.h>
#include <sys/epoll.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("misctest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int openat2_(int dirfd, const char *path, uint64_t flags, uint64_t mode, uint64_t resolve)
{
    struct open_how how = { flags, mode, resolve };
    return (int)syscall(SYS_openat2, dirfd, path, &how, sizeof how);
}

static pthread_mutex_t robust;

static void *die_holding(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&robust);
    return 0;                           /* and the thread ends, holding it */
}

/* /proc/self/environ: the environment execve gave, NUL-separated */
static int environ_child(void)
{
    char buf[64];
    int fd = open("/proc/self/environ", O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof buf);
    return !(n == 21 && !memcmp(buf, "A=1\0RAINYDAY_ENV=yes\0", 21));
}

static void environ_test(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { "misctest", "--environ", 0 }, *env[] = { "A=1", "RAINYDAY_ENV=yes", 0 };
        execve("/proc/self/exe", args, env);
        _exit(2);
    }
    int st = -1;
    waitpid(pid, &st, 0);
    check("/proc/self/environ", WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* sysfs: boot_vga on VGA controllers only (mutter's primary GPU), 1 on
   the first; QEMU's pc has its standard VGA */
/* getdents64: each record's padding, after its name's NUL, is zeros
   (kernel heap was there: the second audit) */
static void dirent_pad_test(void)
{
    mkdir("/tmp/padtest", 0755);
    const char *names[] = { "a", "bb", "ccc", "dddd", "eeeee", "ffffff", "ggggggg" };
    for (int i = 0; i < 7; i++) {
        char p[64];
        snprintf(p, sizeof p, "/tmp/padtest/%s", names[i]);
        close(open(p, O_CREAT | O_WRONLY, 0644));
    }
    int d = open("/tmp/padtest", O_RDONLY | O_DIRECTORY);
    char buf[4096];
    long n = syscall(SYS_getdents64, d, buf, sizeof buf);
    int dirty = 0;
    for (long o = 0; o < n;) {
        unsigned short reclen;
        memcpy(&reclen, buf + o + 16, 2);
        const char *name = buf + o + 19;
        size_t at = 19 + strlen(name) + 1;
        for (size_t k = at; k < reclen; k++)
            dirty |= buf[o + k] != 0;
        o += reclen;
    }
    close(d);
    for (int i = 0; i < 7; i++) {
        char p[64];
        snprintf(p, sizeof p, "/tmp/padtest/%s", names[i]);
        unlink(p);
    }
    rmdir("/tmp/padtest");
    if (n <= 0 || dirty)
        printf("misctest: FAIL getdents padding (%ld, dirty %d)\n", n, dirty), bad = 1;
}

static void boot_vga_test(void)
{
    DIR *dd = opendir("/sys/bus/pci/devices");
    if (!dd)
        return;
    int vgas = 0, ones = 0, stray = 0;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.')
            continue;
        char p[300], v[32] = "";
        snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/class", e->d_name);
        FILE *f = fopen(p, "r");
        if (f) { if (!fgets(v, sizeof v, f)) v[0] = 0; fclose(f); }
        int vga = strncmp(v, "0x0300", 6) == 0;
        snprintf(p, sizeof p, "/sys/bus/pci/devices/%s/boot_vga", e->d_name);
        f = fopen(p, "r");
        if (!f) {
            if (vga)
                stray++;
            continue;
        }
        if (!vga)
            stray++;
        vgas++;
        if (fgets(v, sizeof v, f) && v[0] == '1')
            ones++;
        fclose(f);
    }
    closedir(dd);
    if (vgas && (ones != 1 || stray))
        printf("misctest: FAIL boot_vga (%d VGA, %d say 1, %d wrong)\n", vgas, ones, stray), bad = 1;
}

/* /proc/self/fd by place (0192's procfs follow-up of the getdents fix):
   descriptors closed between two getdents move no other entry; each one
   still open comes once */
static void procfd_place_test(void)
{
    int fds[40], seen[1024] = { 0 }, dup = 0;
    for (int i = 0; i < 40; i++)
        fds[i] = open("/dev/null", O_RDONLY);
    int d = open("/proc/self/fd", O_RDONLY | O_DIRECTORY);
    char buf[128];                      /* a few entries a read */
    int reads = 0;
    for (long n; (n = syscall(SYS_getdents64, d, buf, sizeof buf)) > 0; reads++) {
        for (long o = 0; o < n;) {
            unsigned short reclen;
            memcpy(&reclen, buf + o + 16, 2);
            const char *name = buf + o + 19;
            if (name[0] >= '0' && name[0] <= '9') {
                int k = atoi(name);
                if (k >= 0 && k < 1024)
                    dup |= seen[k]++ != 0;
            }
            o += reclen;
        }
        if (fds[9] >= 0 && fds[0] >= 0 && seen[fds[9]])   /* (once read past them) */
            for (int i = 0; i < 10; i++)
                close(fds[i]), fds[i] = -1;
    }
    close(d);
    int missed = 0;
    for (int i = 10; i < 40; i++)
        missed += fds[i] >= 0 && !seen[fds[i]];
    for (int i = 10; i < 40; i++)
        close(fds[i]);
    if (reads < 3 || fds[0] >= 0 || dup || missed)
        printf("misctest: FAIL /proc/self/fd by place (reads %d, dup %d, missed %d)\n", reads, dup, missed), bad = 1;
}

/* MDS (0163): booted with mds=force, an affected CPU's buffers are
   cleared on every way back to user mode, and sysfs says so */
static void mds_test(void)
{
    char cl[1024] = "", v[128] = "";
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, cl, sizeof cl - 1);
        cl[n > 0 ? n : 0] = 0;
        close(fd);
    }
    fd = open("/sys/devices/system/cpu/vulnerabilities/mds", O_RDONLY);
    if (fd < 0)
        return;                         /* (a CPU whose flaws are not known) */
    ssize_t n = read(fd, v, sizeof v - 1);
    v[n > 0 ? n : 0] = 0;
    close(fd);
    if (strstr(cl, "mds=force") && strncmp(v, "Not affected", 12) && strncmp(v, "Mitigation", 10))
        printf("misctest: FAIL mds=force, yet mds says %s", v), bad = 1;
}

/* a packet cut short: its own length by MSG_TRUNC (runc asks so, with no buffer), msg_flags by recvmsg */
static void lengths(int type)
{
    int sv[2];
    char b[8];
    check("socketpair", socketpair(AF_UNIX, type, 0, sv) == 0 && send(sv[0], "0123456789", 10, 0) == 10 &&
                        send(sv[0], "abc", 3, 0) == 3);
    check("a packet's length, peeked", recv(sv[1], 0, 0, MSG_PEEK | MSG_TRUNC) == 10);
    check("cut without MSG_TRUNC", recv(sv[1], b, 4, MSG_PEEK) == 4 && !memcmp(b, "0123", 4));
    struct iovec v = { b, 4 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    check("recvmsg says it was cut", recvmsg(sv[1], &m, 0) == 4 && (m.msg_flags & MSG_TRUNC));
    m.msg_flags = 0;
    check("and when it was not", recvmsg(sv[1], &m, MSG_TRUNC) == 3 && !(m.msg_flags & MSG_TRUNC));
    close(sv[0]), close(sv[1]);
}

/* one side done writing is no hangup: the other may still write (dockerd takes one for a client that left) */
static void half_closed(void)
{
    int sv[2];
    char b[4];
    check("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && shutdown(sv[0], SHUT_WR) == 0);
    struct pollfd p = { sv[1], POLLIN | POLLOUT | POLLRDHUP, 0 };
    check("half closed: in, out and RDHUP, no HUP", poll(&p, 1, 0) == 1 && p.revents == (POLLIN | POLLOUT | POLLRDHUP));
    check("and it can still be written to", write(sv[1], "x", 1) == 1 && read(sv[0], b, 4) == 1);
    close(sv[0]);
    check("closed: HUP", poll(&p, 1, 0) == 1 && (p.revents & POLLHUP));
    close(sv[1]);
}

/* one route asked for: 127.0.0.1's is local, by lo */
static void route_asked(void)
{
    struct { struct nlmsghdr h; struct rtmsg r; struct rtattr a; unsigned char ip[4]; } q;
    char b[1024];
    memset(&q, 0, sizeof q);
    q.h.nlmsg_len = sizeof q, q.h.nlmsg_type = RTM_GETROUTE, q.h.nlmsg_flags = NLM_F_REQUEST;
    q.r.rtm_family = AF_INET, q.r.rtm_dst_len = 32;
    q.a.rta_len = 8, q.a.rta_type = RTA_DST;
    q.ip[0] = 127, q.ip[3] = 1;
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq lo;
    memset(&lo, 0, sizeof lo);
    strcpy(lo.ifr_name, "lo");
    if (ioctl(u, SIOCGIFFLAGS, &lo) == 0 && !(lo.ifr_flags & IFF_UP)) {
        lo.ifr_flags |= IFF_UP;
        ioctl(u, SIOCSIFFLAGS, &lo);    /* (down in a bare guest: no route then) */
    }
    close(u);
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    check("ask", send(fd, &q, sizeof q, 0) == sizeof q && recv(fd, b, sizeof b, 0) > 0);
    struct nlmsghdr *h = (void *)b;
    struct rtmsg *r = (void *)(h + 1);
    check("the route to 127.0.0.1", h->nlmsg_type == RTM_NEWROUTE && r->rtm_type == RTN_LOCAL && r->rtm_dst_len == 32);
    close(fd);
}

/* whose a pipe or socket with no name is (containerd hands a container its output so) */
static int reopened(int fd)     /* by user 1000: 0, or errno */
{
    char n[32];
    int st = 0;
    snprintf(n, sizeof n, "/proc/self/fd/%d", fd);
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) || setuid(1000))
            _exit(255);
        _exit(open(n, O_WRONLY) >= 0 ? 0 : errno);
    }
    waitpid(pid, &st, 0);
    return WEXITSTATUS(st);
}

static void owners(void)
{
    int p[2], sv[2];
    struct stat st;
    check("pipe", pipe(p) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    check("a pipe is its maker's", fstat(p[1], &st) == 0 && st.st_uid == getuid() && (st.st_mode & 07777) == 0600);
    if (getuid() == 0) {
        check("another user cannot open it", reopened(p[1]) == EACCES);
        check("fchown a pipe", fchown(p[1], 1000, 1001) == 0 && fstat(p[0], &st) == 0 && st.st_uid == 1000 &&
                               st.st_gid == 1001);
        check("then that user can", reopened(p[1]) == 0);
        check("fchown a socket", fchown(sv[0], 1000, -1) == 0 && fstat(sv[0], &st) == 0 && st.st_uid == 1000);
    }
    check("fchmod a pipe", fchmod(p[0], 0640) == 0 && fstat(p[1], &st) == 0 && (st.st_mode & 07777) == 0640);
    close(p[0]), close(p[1]), close(sv[0]), close(sv[1]);
}

/* 0163: Spectre v1 mitigated on x86-64 (user pointers masked, user-indexed
   tables by array_index_nospec), so the file never says Vulnerable there;
   and a kernel address is still refused (the mask only works under speculation) */
static void spectre_v1_test(void)
{
#if defined(__x86_64__)
    char v[128] = "";
    int fd = open("/sys/devices/system/cpu/vulnerabilities/spectre_v1", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, v, sizeof v - 1);
        v[n > 0 ? n : 0] = 0;
        close(fd);
        if (!strncmp(v, "Vulnerable", 10))
            printf("misctest: FAIL spectre_v1 says %s", v), bad = 1;
    }
    fd = open("/sys/devices/system/cpu/vulnerabilities/spectre_v2", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, v, sizeof v - 1);
        v[n > 0 ? n : 0] = 0;
        close(fd);
        printf("misctest: spectre_v2: %s", v);
    }
    errno = 0;
    if (write(1, (const void *)0xffff800000000000ul, 1) != -1 || errno != EFAULT)
        printf("misctest: FAIL a kernel address written out: errno %d\n", errno), bad = 1;
    errno = 0;
    if (write(1, (const void *)0x00007ffffffffff0ul, 64) != -1 || errno != EFAULT)
        printf("misctest: FAIL a range past the user half: errno %d\n", errno), bad = 1;
#endif
}

/* /proc/devices names every major served: systemd's DeviceAllow=char-drm
   (logind) is looked up there, and a name missing became a device refused */
static void proc_devices_test(void)
{
    char buf[2048];
    int fd = open("/proc/devices", O_RDONLY), n = fd >= 0 ? (int)read(fd, buf, sizeof buf - 1) : -1;
    if (fd >= 0)
        close(fd);
    buf[n > 0 ? n : 0] = 0;
    char *blk = strstr(buf, "Block devices:");
    check("/proc/devices: 226 drm", strstr(buf, "\n226 drm\n") && strstr(buf, "\n226 drm\n") < blk);
    check("/proc/devices: 13 input", strstr(buf, "\n 13 input\n") != 0);
    check("/proc/devices: 254 virtblk", blk && strstr(blk, "\n254 virtblk\n") != 0);
}

static volatile int chlds, usr2s;

static void on_chld(int sig)
{
    (void)sig;
    chlds++;
}

static void on_usr2(int sig)
{
    (void)sig;
    usr2s++;
}

/* the argument checks Linux makes that LTP found missing (0233) */
static long status_kb(const char *name)
{
    char l[200];
    long v = 0;
    FILE *f = fopen("/proc/self/status", "r");
    while (f && fgets(l, sizeof l, f))
        if (strncmp(l, name, strlen(name)) == 0)
            v = atol(l + strlen(name));
    if (f)
        fclose(f);
    return v;
}

/* numbers that are an arch's own: a flag or call that the port took for
   another, or for nothing (LTP on mips) */
static void own_numbers(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    /* MAP_LOCKED locks (mips and powerpc: ignored), and a flag nobody has is told */
    long had = status_kb("VmLck:");
    char *p = mmap(0, (size_t)(4 * pg), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
    check("MAP_LOCKED", p != MAP_FAILED && status_kb("VmLck:") - had == 4 * pg / 1024);
    munmap(p, (size_t)(4 * pg));
    int m = (int)syscall(SYS_memfd_create, "own", 0);
    errno = 0;
    check("MAP_SHARED_VALIDATE with an unknown flag", ftruncate(m, pg) == 0 &&
          mmap(0, (size_t)pg, PROT_READ, 3 | 0x800000, m, 0) == MAP_FAILED && errno == EOPNOTSUPP);
    close(m);
    /* TCGETA, the old struct termio */
#ifdef __powerpc__
    unsigned long tcgeta = 0x40147417;
#else
    unsigned long tcgeta = TCGETA;
#endif
    int t = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (t >= 0) {
        struct { unsigned short i, o, c, l; unsigned char line, cc[31]; } o;
        struct termios n;
        memset(&o, 0xFF, sizeof o);
        check("TCGETA", ioctl(t, tcgeta, &o) == 0 && tcgetattr(t, &n) == 0 && o.i == (unsigned short)n.c_iflag &&
              o.o == (unsigned short)n.c_oflag && o.l == (unsigned short)n.c_lflag && o.cc[0] == n.c_cc[0] &&
              o.cc[1] == n.c_cc[1] && o.cc[3] == n.c_cc[3]);
        errno = 0;
        check("... a bad address", ioctl(t, tcgeta, 8L) == -1 && errno == EFAULT);
        close(t);
    }
    int st;
    fflush(stdout);
    /* a child that exited and is not waited for still has its scheduling */
    pid_t c = fork();
    if (c == 0)
        _exit(0);
    siginfo_t si;
    struct sched_param sp = { .sched_priority = 9 };
    check("an exited child's scheduler", waitid(P_PID, (id_t)c, &si, WEXITED | WNOWAIT) == 0 && sched_getscheduler(c) == SCHED_OTHER &&
          sched_getparam(c, &sp) == 0 && sp.sched_priority == 0);
    waitpid(c, 0, 0);
    /* epoll_pwait2's time: on 32 bits what follows tv_nsec is padding */
#ifdef SYS_epoll_pwait2
    int ep = epoll_create1(0);
    struct epoll_event ev;
    union { int64_t v[2]; uint32_t w[4]; } ts = { { 0, 1000000 } };
    if (sizeof(long) == 4)
        ts.w[__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? 2 : 3] = 0x5A5A5A5A;
    check("epoll_pwait2", syscall(SYS_epoll_pwait2, ep, &ev, 1, &ts, 0L, 8L) == 0);
    close(ep);
#endif
#if defined __arm__ || defined __aarch64__ || defined __i386__
    /* a handler without sa_restorer: the kernel's code takes it back */
    for (int info = 0; info < 2; info++) {
        struct { void (*h)(int); unsigned long flags; void *restorer; uint32_t mask[2]; } ka = { on_usr2, info ? SA_SIGINFO : 0, 0, { 0, 0 } };
        usr2s = 0;
        check("rt_sigaction, no restorer", syscall(SYS_rt_sigaction, SIGUSR2, &ka, 0L, 8L) == 0 && raise(SIGUSR2) == 0 &&
              raise(SIGUSR2) == 0 && usr2s == 2);
    }
    usr2s = 0;
    signal(SIGUSR2, SIG_DFL);
#endif
    /* a word at an odd address where nothing is: SIGSEGV, not SIGBUS */
    fflush(stdout);
    c = fork();
    if (c == 0) {
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        volatile int *volatile bad = (volatile int *)5;
#ifdef __arm__                          /* (one that must be aligned: a plain load need not be) */
        __asm__ volatile("ldrd r2, r3, [%0]" : : "r"(bad) : "r2", "r3", "memory");
#endif
        _exit(*bad ? 1 : 2);
    }
    check("a misaligned read of nothing: SIGSEGV", waitpid(c, &st, 0) == c && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
}

static void ltp_checks(const char *dir)
{
    own_numbers();
    char path[300];
    snprintf(path, sizeof path, "%s/ltpchk.%d", dir, getpid());
    long pg = sysconf(_SC_PAGESIZE);

    /* process_vm_readv: lengths negative as ssize_t (copied on past both) */
    char a[64] = "from", b[64] = "";
    struct iovec l = { b, (size_t)-1 }, r = { a, (size_t)-1 };
    errno = 0;
    check("process_vm_readv of ~0: EINVAL", process_vm_readv(getpid(), &l, 1, &r, 1, 0) == -1 && errno == EINVAL);
    errno = 0;
    check("process_vm_writev of ~0: EINVAL", process_vm_writev(getpid(), &r, 1, &l, 1, 0) == -1 && errno == EINVAL);
    l.iov_len = r.iov_len = sizeof a;
    check("process_vm_readv", process_vm_readv(getpid(), &l, 1, &r, 1, 0) == sizeof a && !strcmp(b, "from"));

    /* file handles */
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600), mnt = -1;
    union { struct file_handle h; char room[sizeof(struct file_handle) + 128]; } h;
    memset(&h, 0, sizeof h);
    errno = 0;
    check("no room for a handle: EOVERFLOW, and the mount told",
          name_to_handle_at(AT_FDCWD, path, &h.h, &mnt, 0) == -1 && errno == EOVERFLOW && mnt >= 0 &&
          h.h.handle_bytes > 0);
    h.h.handle_bytes = 0;
    errno = 0;
    check("a bad place for the mount's id: EFAULT",
          syscall(SYS_name_to_handle_at, AT_FDCWD, path, &h.h, 8L, 0) == -1 && errno == EFAULT);
    if (geteuid() == 0) {
        memset(&h, 0, sizeof h);
        errno = 0;
        check("a handle of 0 bytes: EINVAL", open_by_handle_at(AT_FDCWD, &h.h, O_RDONLY) == -1 && errno == EINVAL);
    }

    /* statx */
    struct statx sx;
    errno = 0;
    check("statx, unknown flags: EINVAL", statx(AT_FDCWD, path, 1, 0x7ff, &sx) == -1 && errno == EINVAL);
    errno = 0;
    check("statx, both syncs: EINVAL", statx(AT_FDCWD, path, 0x6000, 0x7ff, &sx) == -1 && errno == EINVAL);
    errno = 0;
    check("statx, the reserved mask bit: EINVAL", statx(AT_FDCWD, path, 0, 1u << 31, &sx) == -1 && errno == EINVAL);
    check("statx, its good flags", statx(AT_FDCWD, path, 0x2800 | AT_SYMLINK_NOFOLLOW, 0x7ff, &sx) == 0);

    /* futex requeue: negative counts, before the value */
    uint32_t f[2] = { 1, 2 };
    errno = 0;
    check("requeue -1: EINVAL", syscall(SYS_futex, f, 4, 1, -1L, f + 1, 1) == -1 && errno == EINVAL);
    errno = 0;
    check("wake -1: EINVAL", syscall(SYS_futex, f, 4, -1, 1L, f + 1, 9) == -1 && errno == EINVAL);
    check("requeue nobody", syscall(SYS_futex, f, 4, 1, 1L, f + 1, 1) == 0);

    /* a memfd sealed against shrinking: opened again with O_TRUNC EPERM
       (the open did, the file kept its size) */
    int m = memfd_create("ltpchk", MFD_ALLOW_SEALING);
    char pf[64];
    snprintf(pf, sizeof pf, "/proc/self/fd/%d", m);
    check("seal", ftruncate(m, pg) == 0 && fcntl(m, F_ADD_SEALS, F_SEAL_SHRINK) == 0);
    errno = 0;
    check("a sealed memfd truncated by open: EPERM", open(pf, O_RDWR | O_TRUNC) == -1 && errno == EPERM);
    check("... not by a plain open", close(open(pf, O_RDWR)) == 0);
    close(m);

    /* mincore: a page another mapping read in is in memory for this one */
    char *fill = calloc(2, (size_t)pg), v[2] = "";
    check("fill", fill && write(fd, fill, (size_t)pg * 2) == pg * 2);
    free(fill);
    char *q = mmap(0, (size_t)pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("mincore sees the page cache", q != MAP_FAILED && mincore(q, (size_t)pg * 2, (void *)v) == 0 &&
                                         (v[0] & 1) && (v[1] & 1));

    /* madvise: locked pages stay; KSM there is none */
    check("mlock", mlock(q, (size_t)pg) == 0);
    q[0] = 'x';
    errno = 0;
    check("MADV_DONTNEED of locked pages: EINVAL", madvise(q, (size_t)pg, MADV_DONTNEED) == -1 && errno == EINVAL);
    check("... their bytes kept", q[0] == 'x');
    check("MADV_DONTNEED_LOCKED", madvise(q, (size_t)pg, 24) == 0 && q[0] == 0);
    check("munlock", munlock(q, (size_t)pg) == 0 && madvise(q, (size_t)pg, MADV_DONTNEED) == 0);
    if (access("/sys/kernel/mm/ksm", F_OK) < 0) {
        errno = 0;
        check("MADV_MERGEABLE: EINVAL", madvise(q, (size_t)pg, MADV_MERGEABLE) == -1 && errno == EINVAL);
    }
    munmap(q, (size_t)pg * 2);

    /* prctl */
    errno = 0;
    check("PR_GET_SPECULATION_CTRL's rest: EINVAL", prctl(52, 0L, 1L, 0L, 0L) == -1 && errno == EINVAL);
    pid_t c = fork();
    if (c == 0) {
        prctl(PR_SET_TIMERSLACK, 70000L);
        pid_t g = fork();
        if (g == 0) {
            int ok = prctl(PR_GET_TIMERSLACK) == 70000;
            prctl(PR_SET_TIMERSLACK, 1L);
            prctl(PR_SET_TIMERSLACK, 0L);
            _exit(ok && prctl(PR_GET_TIMERSLACK) == 70000 ? 0 : 1);
        }
        int st = 1;
        waitpid(g, &st, 0);
        _exit(st ? 1 : 0);
    }
    int st = 1;
    waitpid(c, &st, 0);
    check("a child's timer slack goes back to its parent's", st == 0);

    /* waitpid finds the child whose exit's signal woke it (no SA_RESTART:
       it was EINTR, the child a zombie already) */
    struct sigaction sa, was_chld;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_chld;
    sigaction(SIGCHLD, &sa, &was_chld);
    int eintr = 0;
    for (int i = 0; i < 100; i++) {
        if ((c = fork()) == 0) {
            usleep(200);
            _exit(0);
        }
        while (waitpid(c, &st, 0) < 0 && errno == EINTR)
            eintr++;
    }
    sigaction(SIGCHLD, &was_chld, 0);
    check("waitpid, the child's own SIGCHLD: not EINTR", eintr == 0);

    fflush(stdout);
    /* SIGCHLD ignored, or SA_NOCLDWAIT: children leave nothing behind
       (they stayed zombies till their parent's exit) */
    if ((c = fork()) == 0) {
        pid_t k[20];
        int ok = 1;
        for (int round = 0; round < 2; round++) {
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = round ? on_chld : SIG_IGN;
            sa.sa_flags = round ? SA_NOCLDWAIT | SA_RESTART : 0;
            sigaction(SIGCHLD, &sa, 0);
            chlds = 0;
            for (int i = 0; i < 20; i++)
                if ((k[i] = fork()) == 0)
                    _exit(3);
            int e, w;
            while ((w = waitpid(-1, 0, 0)) < 0 && errno == EINTR)
                ;
            e = errno;
            if (w != -1 || e != ECHILD)
                printf("misctest: SIGCHLD %s: waitpid %d, errno %d\n", round ? "NOCLDWAIT" : "ignored", w, e), ok = 0;
            for (int i = 0; i < 20; i++)
                if (kill(k[i], 0) == 0)
                    printf("misctest: SIGCHLD %s: %d still there\n", round ? "NOCLDWAIT" : "ignored", k[i]), ok = 0;
            if (round && !chlds)
                printf("misctest: NOCLDWAIT: no signal\n"), ok = 0;
        }
        fflush(stdout);
        _exit(ok ? 0 : 1);
    }
    waitpid(c, &st, 0);
    check("children of who ignores SIGCHLD", st == 0);

    /* clone's own exit signal; who sends another than SIGCHLD is for
       __WCLONE and __WALL to wait for */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr2;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &sa, 0);
#ifdef __s390x__
    c = syscall(SYS_clone, 0L, (long)SIGUSR2, 0L, 0L, 0L);
#else
    c = syscall(SYS_clone, (long)SIGUSR2, 0L, 0L, 0L, 0L);
#endif
    if (c == 0)
        _exit(5);
    errno = 0;
    check("waitpid of a clone that sends SIGUSR2: ECHILD", waitpid(c, &st, 0) == -1 && errno == ECHILD);
    check("... __WALL", waitpid(c, &st, 0x40000000) == c && WEXITSTATUS(st) == 5);
    check("... which sent it", usr2s == 1);
    signal(SIGUSR2, SIG_DFL);

    /* sysinfo's uptime is the time namespace's, as /proc/uptime's */
    if (geteuid() == 0 && (c = fork()) == 0) {
        struct sysinfo si;
        int o = unshare(0x80) == 0 ? open("/proc/self/timens_offsets", O_WRONLY) : -1;
        if (o < 0 || write(o, "boottime 100000 0", 17) != 17)
            _exit(0);                   /* (no time namespaces here) */
        pid_t g = fork();
        if (g == 0)
            _exit(sysinfo(&si) == 0 && si.uptime >= 100000 ? 0 : 1);
        waitpid(g, &st, 0);
        _exit(st ? 1 : 0);
    } else if (geteuid() == 0) {
        waitpid(c, &st, 0);
        check("sysinfo's uptime in a time namespace", st == 0);
    }

    /* unlinkat's flags */
    errno = 0;
    check("unlinkat, unknown flags: EINVAL", unlinkat(AT_FDCWD, path, 9999) == -1 && errno == EINVAL);

    /* a directory removed while open lists nothing: ENOENT */
    char dp[320];
    snprintf(dp, sizeof dp, "%s.d", path);
    check("mkdir", mkdir(dp, 0700) == 0);
    int dd = open(dp, O_RDONLY | O_DIRECTORY);
    char de[1024] __attribute__((aligned(8)));
    check("rmdir", rmdir(dp) == 0);
    errno = 0;
    check("getdents of a removed directory: ENOENT",
          syscall(SYS_getdents64, dd, de, sizeof de) == -1 && errno == ENOENT);
    close(dd);

    /* setpgid: a child of another session, a session's leader EPERM; a
       child after its exec EACCES */
    int up[2], down[2];
    char ch;
    check("pipes", pipe(up) == 0 && pipe(down) == 0);
    if ((c = fork()) == 0) {
        setsid();
        errno = 0;
        int ok = setpgid(0, 0) == -1 && errno == EPERM;
        if (write(up[1], ok ? "y" : "n", 1) != 1 || read(down[0], &ch, 1) != 1)
            _exit(1);
        _exit(0);
    }
    check("setpgid by a session's leader: EPERM", read(up[0], &ch, 1) == 1 && ch == 'y');
    errno = 0;
    check("setpgid of another session's child: EPERM", setpgid(c, getpgrp()) == -1 && errno == EPERM);
    check("go", write(down[1], "x", 1) == 1);
    waitpid(c, &st, 0);
    int gone[2];
    check("pipe", pipe2(gone, O_CLOEXEC) == 0);
    if ((c = fork()) == 0) {
        dup2(down[0], 0);
        execl("/proc/self/exe", "misctest", "--wait", (char *)0);
        _exit(1);
    }
    close(gone[1]);
    check("its exec", read(gone[0], &ch, 1) == 0);      /* (the pipe's other end closed by it) */
    errno = 0;
    check("setpgid of a child after its exec: EACCES", setpgid(c, c) == -1 && errno == EACCES);
    check("go", write(down[1], "x", 1) == 1);
    waitpid(c, &st, 0);
    close(gone[0]), close(up[0]), close(up[1]), close(down[0]), close(down[1]);

    /* O_NOATIME: the access time stays; without it (relatime, and it is
       older than the last write) it moves */
    struct stat s0, s1, s2;
    struct timespec old[2] = { { 1000000, 0 }, { 2000000, 0 } };
    check("utimensat", utimensat(AT_FDCWD, path, old, 0) == 0 && stat(path, &s0) == 0);
    int na = open(path, O_RDONLY | O_NOATIME);
    check("a read, O_NOATIME", read(na, &ch, 1) == 1 && stat(path, &s1) == 0 && s1.st_atime == s0.st_atime);
    close(na);
    na = open(path, O_RDONLY);
    struct statvfs sv;
    check("a read", read(na, &ch, 1) == 1 && stat(path, &s2) == 0);
    if (statvfs(path, &sv) == 0 && !(sv.f_flag & ST_NOATIME))
        check("... moves the access time", s2.st_atime > s0.st_atime);
    close(na);

    /* a set-gid program made in a set-gid directory by one not of its group:
       not set-gid (the file gets the group; also when the umask takes the x) */
    if (geteuid() == 0) {
        check("a set-gid directory", mkdir(dp, 0777) == 0 && chown(dp, 65534, 4321) == 0 && chmod(dp, 02777) == 0);
        if ((c = fork()) == 0) {
            char g[340];
            snprintf(g, sizeof g, "%s/f", dp);
            int ok = setgroups(0, 0) == 0 && setgid(65534) == 0 && setuid(65534) == 0;
            umask(010);
            int gf = open(g, O_CREAT | O_RDWR, 02777);
            ok = ok && gf >= 0 && fstat(gf, &s1) == 0 && s1.st_gid == 4321 && !(s1.st_mode & S_ISGID);
            unlink(g);
            umask(0);
            gf = open(g, O_CREAT | O_RDWR, 02767);      /* (no group x: no program, mandatory locking's mark) */
            ok = ok && gf >= 0 && fstat(gf, &s1) == 0 && (s1.st_mode & 07777) == 02767;
            unlink(g);
            _exit(ok ? 0 : 1);
        }
        st = 1;
        waitpid(c, &st, 0);
        check("a set-gid file by one not of the group: not set-gid", st == 0);
        rmdir(dp);
    }

    /* unshare(CLONE_FILES) with a descriptor past a lowered fs.nr_open */
    FILE *no = geteuid() == 0 ? fopen("/proc/sys/fs/nr_open", "r+") : 0;
    long was = 0;
    if (no && fscanf(no, "%ld", &was) == 1 && dup2(fd, 65) == 65) {
        c = syscall(SYS_clone,
#ifdef __s390x__
                    0L, CLONE_FILES | SIGCHLD,
#else
                    CLONE_FILES | SIGCHLD, 0L,
#endif
                    0L, 0L, 0L);
        if (c == 0) {
            rewind(no);
            if (fprintf(no, "64") != 2 || fflush(no))
                _exit(2);
            errno = 0;
            int e = unshare(CLONE_FILES) == -1 ? errno : 0;
            rewind(no);
            fprintf(no, "%ld", was);
            fflush(no);
            _exit(e == EMFILE ? 0 : 1);
        }
        st = 1;
        waitpid(c, &st, 0);
        check("unshare past fs.nr_open: EMFILE", st == 0);
        close(65);
    }
    if (no)
        fclose(no);
    close(fd);
    unlink(path);
}

/* sysinfo's loads (16 bits of fraction) are /proc/loadavg's: busy until the
   average, taken every 5 s, is not 0 (twice more if one fell in between) */
static int loads(void)
{
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int tries = 0; tries < 3; ) {
        double a = 0;
        struct sysinfo si;
        FILE *f = fopen("/proc/loadavg", "r");
        if (!f || fscanf(f, "%lf", &a) != 1 || sysinfo(&si) < 0)
            return 0;
        fclose(f);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (a > 0) {
            double d = si.loads[0] / 65536.0 - a;
            if (d > -0.011 && d < 0.011)
                return 1;
            printf("misctest: loadavg %.2f, sysinfo %.3f\n", a, si.loads[0] / 65536.0);
            tries++;
        } else if (t.tv_sec - t0.tv_sec > 60)
            return 0;
    }
    return 0;
}

int main(int argc, char **argv)
{
    owners();
    lengths(SOCK_SEQPACKET);
    lengths(SOCK_DGRAM);
    half_closed();
    route_asked();
    if (argc > 1 && !strcmp(argv[1], "--wait")) {       /* (ltp_checks: a child after its exec) */
        char c;
        return read(0, &c, 1) != 1;
    }
    if (argc > 1 && !strcmp(argv[1], "--environ"))
        return environ_child();
    environ_test();
    boot_vga_test();
    proc_devices_test();
    dirent_pad_test();
    procfd_place_test();
    mds_test();
    spectre_v1_test();
    const char *base = argc > 1 ? argv[1] : "/tmp";
    char dir[256], path[300], link[300], sub[300];
    snprintf(dir, sizeof dir, "%s/misc.%d", base, getpid());
    snprintf(path, sizeof path, "%s/f", dir);
    snprintf(link, sizeof link, "%s/l", dir);
    snprintf(sub, sizeof sub, "%s/sub", dir);
    check("mkdir", mkdir(dir, 0755) == 0 && mkdir(sub, 0755) == 0);
    /* trailing slashes name the same directory; "/" and "///" exist */
    char slashed[310];
    snprintf(slashed, sizeof slashed, "%s/t//", dir);
    struct stat ts;
    check("mkdir dir//", mkdir(slashed, 0755) == 0 && stat(slashed, &ts) == 0 && S_ISDIR(ts.st_mode) &&
                         mkdir(slashed, 0755) == -1 && errno == EEXIST && rmdir(slashed) == 0);
    check("mkdir /", mkdir("/", 0755) == -1 && errno == EEXIST && mkdir("///", 0755) == -1 && errno == EEXIST);

    /* creat, utime */
    int fd = creat(path, 0644);
    check("creat", fd >= 0 && write(fd, "data", 4) == 4);
    close(fd);
    struct utimbuf ut = { 1000000, 2000000 };
    struct stat st;
    check("utime", utime(path, &ut) == 0 && stat(path, &st) == 0 && st.st_mtime == 2000000);
    check("utime now", utime(path, 0) == 0 && stat(path, &st) == 0 && st.st_mtime > 2000000);
    check("symlink", symlink("f", link) == 0);

    /* close_range */
    int a = open(path, O_RDONLY), b = dup(a), c = dup(a);
    check("close_range cloexec", syscall(SYS_close_range, b, c, 4) == 0 &&
                                 (fcntl(b, F_GETFD) & FD_CLOEXEC) && (fcntl(c, F_GETFD) & FD_CLOEXEC) &&
                                 !(fcntl(a, F_GETFD) & FD_CLOEXEC));
    check("close_range", syscall(SYS_close_range, b, ~0U, 0) == 0 && fcntl(b, F_GETFD) == -1 &&
                         fcntl(c, F_GETFD) == -1 && fcntl(a, F_GETFD) == 0);
    check("close_range bad", syscall(SYS_close_range, 5, 4, 0) == -1 && errno == EINVAL);
    close(a);

    /* openat2 */
    int d = open(dir, O_RDONLY | O_DIRECTORY);
    fd = openat2_(d, "f", O_RDONLY, 0, 0);
    check("openat2", fd >= 0);
    close(fd);
    check("openat2 mode", openat2_(d, "f", O_RDONLY, 0644, 0) == -1 && errno == EINVAL);
    struct { struct open_how h; uint64_t extra; } big = { { O_RDONLY, 0, 0 }, 1 };
    check("openat2 E2BIG", syscall(SYS_openat2, d, "f", &big, sizeof big) == -1 && errno == E2BIG);
    big.extra = 0;
    fd = (int)syscall(SYS_openat2, d, "f", &big, sizeof big);
    check("openat2 bigger zero", fd >= 0);
    close(fd);
    check("no symlinks", openat2_(d, "l", O_RDONLY, 0, RESOLVE_NO_SYMLINKS) == -1 && errno == ELOOP);
    fd = openat2_(d, "l", O_RDONLY, 0, 0);
    check("symlink ok", fd >= 0);
    close(fd);
    check("beneath ..", openat2_(d, "../x", O_RDONLY, 0, RESOLVE_BENEATH) == -1 && errno == EXDEV);
    check("beneath abs", openat2_(d, "/etc", O_RDONLY, 0, RESOLVE_BENEATH) == -1 && errno == EXDEV);
    fd = openat2_(d, "sub/../f", O_RDONLY, 0, RESOLVE_BENEATH);
    check("beneath within", fd >= 0);
    close(fd);
    fd = openat2_(d, "/f", O_RDONLY, 0, RESOLVE_IN_ROOT);
    check("in root", fd >= 0);
    close(fd);
    fd = openat2_(d, "../../f", O_RDONLY, 0, RESOLVE_IN_ROOT);
    check("in root ..", fd >= 0);
    close(fd);
    check("in root abs elsewhere", openat2_(d, "/etc/passwd", O_RDONLY, 0, RESOLVE_IN_ROOT) == -1 &&
                                   errno == ENOENT);
    int oa = open("/proc/self/oom_score_adj", O_WRONLY);
    check("oom_score_adj with NULs after it", write(oa, "0\0\0\0", 4) == 4);
    close(oa);
    int root = open("/", O_RDONLY | O_DIRECTORY);
    check("no xdev", openat2_(root, "proc/self/status", O_RDONLY, 0, RESOLVE_NO_XDEV) == -1 &&
                     errno == EXDEV);
    fd = openat2_(root, "proc", O_PATH | O_NOFOLLOW, 0, RESOLVE_NO_XDEV);
    check("no xdev onto a mount, O_PATH|O_NOFOLLOW", fd == -1 && errno == EXDEV);
    fd = openat2_(root, "proc", O_PATH | O_NOFOLLOW, 0, 0);
    check("onto a mount without it", fd >= 0);
    close(fd);
    check("no magic links", openat2_(root, "proc/self/fd/0", O_RDONLY, 0, RESOLVE_NO_MAGICLINKS) == -1 &&
                            errno == ELOOP);
    fd = openat2_(root, "proc/self/fd", O_RDONLY | O_DIRECTORY, 0, RESOLVE_NO_MAGICLINKS);
    check("/proc/self is no magic link", fd >= 0);
    close(fd);
    fd = openat2_(root, "proc/self/fd/0", O_PATH | O_NOFOLLOW, 0, RESOLVE_NO_MAGICLINKS);
    check("a magic link opened as itself", fd >= 0);
    close(fd);
    fd = openat2_(d, "l", O_PATH | O_NOFOLLOW, 0, RESOLVE_NO_SYMLINKS);
    check("a symlink opened as itself", fd >= 0);
    close(fd);
    fd = openat2_(root, "proc/thread-self/status", O_RDONLY, 0, RESOLVE_NO_MAGICLINKS);
    check("nor /proc/thread-self", fd >= 0);
    close(fd);
    int fc = (int)syscall(430 /* fsopen */, "proc", 0);
    if (fc >= 0 && syscall(431 /* fsconfig */, fc, 6, 0, 0, 0) == 0) {
        char n[64];
        int m = (int)syscall(432 /* fsmount */, fc, 0, 0), pd = openat(m, "sys", O_PATH | O_DIRECTORY);
        snprintf(n, sizeof n, "/proc/self/fd/%d", pd);
        fd = open(n, O_RDONLY | O_DIRECTORY);
        check("a directory on a mount that is nowhere, reopened by /proc/self/fd", m >= 0 && pd >= 0 && fd >= 0);
        close(fd), close(pd), close(m);
    }
    close(fc);
    /* through an ordinary symlink: where it leads counts (the second audit) */
    check("symlinks for openat2", symlinkat("/proc/self/status", d, "toproc") == 0 &&
                                  symlinkat("/proc/self/fd/0", d, "tomagic") == 0);
    check("no xdev through a link", openat2_(d, "toproc", O_RDONLY, 0, RESOLVE_NO_XDEV) == -1 && errno == EXDEV);
    check("no magic links through a link", openat2_(d, "tomagic", O_RDONLY, 0, RESOLVE_NO_MAGICLINKS) == -1 &&
                                           errno == ELOOP);
    fd = openat2_(d, "l", O_RDONLY, 0, RESOLVE_NO_XDEV | RESOLVE_NO_MAGICLINKS);
    check("a link within the mount", fd >= 0);
    close(fd);
    unlinkat(d, "toproc", 0);
    unlinkat(d, "tomagic", 0);
    check("cached creat", openat2_(d, "new", O_CREAT | O_WRONLY, 0600, RESOLVE_CACHED) == -1 &&
                          errno == EAGAIN);
    close(root);

    /* fchmodat2 */
    check("fchmodat2", syscall(SYS_fchmodat2, d, "f", 0600, 0) == 0 && stat(path, &st) == 0 &&
                       (st.st_mode & 0777) == 0600);
    check("fchmodat2 nofollow", syscall(SYS_fchmodat2, d, "l", 0600, AT_SYMLINK_NOFOLLOW) == -1 &&
                                errno == EOPNOTSUPP);
    fd = open(path, O_RDONLY);
    check("fchmodat2 empty", syscall(SYS_fchmodat2, fd, "", 0640, AT_EMPTY_PATH) == 0 &&
                             stat(path, &st) == 0 && (st.st_mode & 0777) == 0640);

    /* hints */
    check("readahead", readahead(fd, 0, 4096) == 0);
    check("fadvise", posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL) == 0);
    check("fadvise bad", posix_fadvise(fd, 0, 0, 99) == EINVAL);
    /* (their numbers are s390's own there: 6 and 7, and 4 and 5 are none) */
    check("fadvise DONTNEED", posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0);
    check("fadvise NOREUSE", posix_fadvise(fd, 0, 0, POSIX_FADV_NOREUSE) == 0);
    check("fadvise other", posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED == 4 ? 6 : 4) == EINVAL);
    check("sync_file_range", sync_file_range(fd, 0, 0, SYNC_FILE_RANGE_WRITE) == 0);
    check("syncfs", syscall(SYS_syncfs, fd) == 0);
    check("syncfs bad", syscall(SYS_syncfs, -1) == -1 && errno == EBADF);
    check("sync_file_range bad", sync_file_range(fd, 0, 0, 8) == -1 && errno == EINVAL);
    close(fd);

    check("sysinfo loads", loads());

    ltp_checks(dir);

    /* the old getdents */
    char buf[1024] __attribute__((aligned(8)));
#ifdef SYS_getdents                     /* (not on the arches since 2008) */
    long n = syscall(SYS_getdents, d, buf, sizeof buf);
    int seen_f = 0, seen_sub = 0, seen_dot = 0;
    for (long pos = 0; pos < n;) {
        unsigned short reclen = *(unsigned short *)(buf + pos + 2 * sizeof(long));
        const char *name = buf + pos + 2 * sizeof(long) + 2;
        unsigned char type = buf[pos + reclen - 1];
        if (strcmp(name, "f") == 0 && type == DT_REG)
            seen_f = 1;
        if (strcmp(name, "sub") == 0 && type == DT_DIR)
            seen_sub = 1;
        if (strcmp(name, ".") == 0)
            seen_dot = 1;
        pos += reclen;
    }
    check("getdents", n > 0 && seen_f && seen_sub && seen_dot);
#endif
    /* (it halted the machine) */
    check("reboot: no such command", syscall(SYS_reboot, 0xfee1dead, 672274793, 100, 0) == -1 && (errno == EINVAL || errno == EPERM));
    close(d);

    /* sendmmsg, recvmmsg */
    int sv[2];
    check("socketpair", socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0);
    struct mmsghdr out[3], in[4];
    struct iovec ov[3], iv[4];
    char ob[3][8] = { "one", "two", "three" }, ib[4][8];
    memset(out, 0, sizeof out);
    memset(in, 0, sizeof in);
    for (int i = 0; i < 3; i++) {
        ov[i].iov_base = ob[i];
        ov[i].iov_len = strlen(ob[i]) + 1;
        out[i].msg_hdr.msg_iov = &ov[i];
        out[i].msg_hdr.msg_iovlen = 1;
    }
    for (int i = 0; i < 4; i++) {
        iv[i].iov_base = ib[i];
        iv[i].iov_len = sizeof ib[i];
        in[i].msg_hdr.msg_iov = &iv[i];
        in[i].msg_hdr.msg_iovlen = 1;
    }
    check("sendmmsg", sendmmsg(sv[0], out, 3, 0) == 3 && out[0].msg_len == 4 && out[2].msg_len == 6);
    check("recvmmsg", recvmmsg(sv[1], in, 4, MSG_WAITFORONE, 0) == 3 && in[1].msg_len == 4 &&
                      strcmp(ib[2], "three") == 0);
    check("recvmmsg empty", recvmmsg(sv[1], in, 4, MSG_DONTWAIT, 0) == -1 && errno == EAGAIN);

    /* kcmp */
    pid_t me = getpid();
    int dupd = dup(sv[0]);
    check("kcmp same file", syscall(SYS_kcmp, me, me, KCMP_FILE, sv[0], dupd) == 0);
    check("kcmp other file", syscall(SYS_kcmp, me, me, KCMP_FILE, sv[0], sv[1]) > 0);
    pid_t ch = fork();
    if (ch == 0) {
        pause();
        _exit(0);
    }
    check("kcmp vm", syscall(SYS_kcmp, me, ch, KCMP_VM, 0, 0) > 0 &&
                     syscall(SYS_kcmp, me, me, KCMP_VM, 0, 0) == 0);
    check("kcmp inherited file", syscall(SYS_kcmp, me, ch, KCMP_FILE, sv[0], sv[0]) == 0);
    kill(ch, SIGKILL);
    waitpid(ch, 0, 0);
    close(dupd);

    /* robust futexes: get_robust_list, and owners that die */
    struct robust_list_head *head;
    size_t len;
    check("get_robust_list", syscall(SYS_get_robust_list, 0, &head, &len) == 0 && head && len == 3 * sizeof(long));
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&robust, &ma);
    pthread_t th;
    pthread_create(&th, 0, die_holding, 0);
    pthread_join(th, 0);
    int r = pthread_mutex_lock(&robust);
    check("owner died (thread)", r == EOWNERDEAD);
    if (r == EOWNERDEAD) {
        pthread_mutex_consistent(&robust);
        pthread_mutex_unlock(&robust);
    }
    pthread_mutex_t *shared = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(shared, &ma);
    ch = fork();
    if (ch == 0) {
        pthread_mutex_lock(shared);
        _exit(0);
    }
    waitpid(ch, 0, 0);
    r = pthread_mutex_lock(shared);
    check("owner died (process)", r == EOWNERDEAD);

    /* renameat, linkat: each path from its own directory descriptor */
    int dfd = open(dir, O_RDONLY | O_DIRECTORY), sfd = open(sub, O_RDONLY | O_DIRECTORY);
    char moved[320];
    snprintf(moved, sizeof moved, "%s/g", sub);
    check("renameat two dirs", dfd >= 0 && sfd >= 0 && renameat(dfd, "f", sfd, "g") == 0 &&
                               access(moved, F_OK) == 0 && access(path, F_OK) == -1);
    check("linkat two dirs", linkat(sfd, "g", dfd, "f", 0) == 0 && stat(path, &st) == 0 && st.st_nlink == 2);
    check("renameat back", unlinkat(sfd, "g", 0) == 0);
    close(dfd);
    close(sfd);

    unlink(link);
    unlink(path);
    rmdir(sub);
    rmdir(dir);
    /* a directory's links: 2 (its name, its "."), one more per subdirectory
       (its ".."); rmdir takes that back (systemd's /run had wrapped to 2^32-8) */
    {
        char d[64], e[80];
        struct stat st;
        snprintf(d, sizeof d, "/tmp/nlink.%d", getpid());
        snprintf(e, sizeof e, "%s/sub", d);
        check("nlink new dir", mkdir(d, 0755) == 0 && stat(d, &st) == 0 && st.st_nlink == 2);
        check("nlink subdir", mkdir(e, 0755) == 0 && stat(d, &st) == 0 && st.st_nlink == 3);
        check("nlink rmdir", rmdir(e) == 0 && stat(d, &st) == 0 && st.st_nlink == 2);
        rmdir(d);
    }
    {
        /* a name is cut at 15, as Linux's comm */
        char nm[17] = "";
        check("name 15", prctl(PR_SET_NAME, "(accounts-daemon)") == 0 && prctl(PR_GET_NAME, nm) == 0 &&
                         strcmp(nm, "(accounts-daemo") == 0);
        int cf = open("/proc/self/comm", O_WRONLY);
        check("comm written", cf >= 0 && write(cf, "by-comm", 7) == 7 && prctl(PR_GET_NAME, nm) == 0 &&
                              strcmp(nm, "by-comm") == 0);
        if (cf >= 0)
            close(cf);
        prctl(PR_SET_NAME, "misctest");
        /* locks on a socket (systemd locks its namespace storage socket) */
        int sp[2];
        struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
        check("socket pair", socketpair(AF_UNIX, SOCK_DGRAM, 0, sp) == 0);
        check("socket fcntl lock", fcntl(sp[0], F_SETLKW, &fl) == 0);
        fl.l_type = F_UNLCK;
        check("socket fcntl unlock", fcntl(sp[0], F_SETLK, &fl) == 0);
        check("socket flock", flock(sp[1], LOCK_EX | LOCK_NB) == 0 && flock(sp[1], LOCK_UN) == 0);
        close(sp[0]);
        close(sp[1]);
        /* what waits to be read, and what is sent and not yet read (dbus-broker) */
        int in = -1, out = -1;
        check("stream pair", socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0 && write(sp[0], "hello", 5) == 5);
        check("FIONREAD, TIOCOUTQ", ioctl(sp[1], FIONREAD, &in) == 0 && ioctl(sp[0], TIOCOUTQ, &out) == 0 &&
                                    in == 5 && out == 5);
        char b5[5];
        check("read", read(sp[1], b5, 5) == 5 && ioctl(sp[0], TIOCOUTQ, &out) == 0 && out == 0);
        close(sp[0]);
        close(sp[1]);
    }
    if (geteuid() == 0) {
        /* tmpfs's uid=, gid=, mode= (logind's /run/user/UID) */
        struct stat ts;
        mkdir("/tmp/misc-uid", 0755);
        check("tmpfs uid=", mount("tmpfs", "/tmp/misc-uid", "tmpfs", 0, "mode=0700,uid=1234,gid=5678") == 0 &&
                            stat("/tmp/misc-uid", &ts) == 0 && ts.st_uid == 1234 && ts.st_gid == 5678 &&
                            (ts.st_mode & 07777) == 0700);
        umount("/tmp/misc-uid");
        rmdir("/tmp/misc-uid");
    }
    /* PR_SET_MM's ARG_START/ARG_END: the arguments elsewhere, as systemd's
       rename_process (the start first; EINVAL, as a start above the old
       end is: the end first); /proc/self/cmdline reads them there. Not
       root: EPERM, nothing to see */
    {
        char *pg = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memcpy(pg, "renamed\0", 8);
        unsigned long st = (unsigned long)pg, en = st + 8;
        int r = prctl(35 /* PR_SET_MM */, 8 /* ARG_START */, st, 0, 0);
        if (r == 0)
            r = prctl(35, 9 /* ARG_END */, en, 0, 0);
        else if (errno == EINVAL && (r = prctl(35, 9, en, 0, 0)) == 0)
            r = prctl(35, 8, st, 0, 0);
        if (r == 0) {
            char cl[64] = "";
            FILE *f = fopen("/proc/self/cmdline", "r");
            size_t k = f ? fread(cl, 1, sizeof cl - 1, f) : 0;
            if (f)
                fclose(f);
            check("PR_SET_MM: cmdline from the new place", k == 8 && strcmp(cl, "renamed") == 0);
        } else
            check("PR_SET_MM: only EPERM unprivileged", errno == EPERM && geteuid() != 0);
    }
    /* I/O ports to a process: refused (EPERM, as Linux in lockdown), not "unsupported" */
#if defined SYS_ioperm && !defined __powerpc64__ && !defined __mips__        /* (x86's) */
    errno = 0;
    check("ioperm refused", syscall(SYS_ioperm, 0x378UL, 3UL, 1) == -1 && errno == EPERM);
    errno = 0;
    check("iopl refused", syscall(SYS_iopl, 3) == -1 && errno == EPERM);
#endif
    /* "" with AT_EMPTY_PATH from AT_FDCWD: the working directory, as Linux
       (systemd's path_pick statx'es so; systemd-nspawn stopped on EBADF) */
    {
        struct stat dot, e;
        struct statx sx;
        char cwd[512];
        if (!getcwd(cwd, sizeof cwd))
            cwd[0] = 0;
        stat(".", &dot);
        check("statx \"\" from AT_FDCWD", statx(AT_FDCWD, "", AT_EMPTY_PATH, STATX_INO, &sx) == 0 && sx.stx_ino == dot.st_ino);
        check("fstatat \"\" from AT_FDCWD", fstatat(AT_FDCWD, "", &e, AT_EMPTY_PATH) == 0 && e.st_ino == dot.st_ino);
        check("faccessat2 \"\" from AT_FDCWD", syscall(SYS_faccessat2, AT_FDCWD, "", F_OK, AT_EMPTY_PATH) == 0);
        check("utimensat \"\" from AT_FDCWD", utimensat(AT_FDCWD, "", 0, AT_EMPTY_PATH) == 0 || errno == EACCES || errno == EPERM);
        struct { unsigned bytes; int type; unsigned char h[128]; } fh = { 128, 0, { 0 } };
        int mid;
        check("name_to_handle_at \"\" from AT_FDCWD",
              syscall(SYS_name_to_handle_at, AT_FDCWD, "", &fh, &mid, AT_EMPTY_PATH) == 0 || errno == EOPNOTSUPP);
        errno = 0;
        char lb[8];
        check("readlinkat \"\" of a directory: ENOENT", readlinkat(AT_FDCWD, "", lb, sizeof lb) == -1 && errno == ENOENT);
        errno = 0;
        check("\"\" without AT_EMPTY_PATH: ENOENT", statx(AT_FDCWD, "", 0, STATX_INO, &sx) == -1 && errno == ENOENT);
    }
    /* linkat's flags: AT_EMPTY_PATH links the file a descriptor is open on
       (ENOENT without CAP_DAC_READ_SEARCH, as Linux before 6.10),
       AT_SYMLINK_FOLLOW through /proc/self/fd/N (systemd's link_fd, then a
       rename over the target: linkat_replace); an unlinked file: ENOENT */
    {
        char d[] = "/tmp/lkXXXXXX";
        if (mkdtemp(d)) {
            int t = open(d, O_DIRECTORY | O_CLOEXEC);
            int f1 = openat(t, "foo", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            close(openat(t, "baz", O_CREAT | O_RDWR | O_CLOEXEC, 0600));
            int o = openat(t, "foo", O_PATH | O_CLOEXEC);
            errno = 0;
            int r = linkat(o, "", t, "tmp1", AT_EMPTY_PATH);
            check("linkat AT_EMPTY_PATH", r == 0 || (errno == ENOENT && geteuid() != 0));
            char p[64];
            snprintf(p, sizeof p, "/proc/self/fd/%d", o);
            check("linkat /proc/self/fd, AT_SYMLINK_FOLLOW", linkat(AT_FDCWD, p, t, "tmp2", AT_SYMLINK_FOLLOW) == 0);
            check("renamed over", renameat(t, "tmp2", t, "baz") == 0);
            struct stat a, b;
            check("the same file", fstat(f1, &a) == 0 && fstatat(t, "baz", &b, 0) == 0 && a.st_ino == b.st_ino);
            errno = 0;
            check("linkat bad flags: EINVAL", linkat(t, "foo", t, "x", 0x8000) == -1 && errno == EINVAL);
            unlinkat(t, "foo", 0);
            unlinkat(t, "tmp1", 0);
            unlinkat(t, "baz", 0);
            errno = 0;
            check("an unlinked file: ENOENT", linkat(AT_FDCWD, p, t, "back", AT_SYMLINK_FOLLOW) == -1 && errno == ENOENT);
            /* reopened by its /proc link: the file itself, not what its text names */
            char got[8] = "";
            int w = open(p, O_RDWR);
            check("an unlinked file reopened by /proc/self/fd", w >= 0 && write(w, "kept", 4) == 4 &&
                  pread(f1, got, 4, 0) == 4 && memcmp(got, "kept", 4) == 0);
            if (w >= 0)
                close(w);
            /* its /proc link's text: where it was, " (deleted)" (systemd's test-tmpfile-util) */
            int u = openat(t, "gone", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            char want[96], got2[128] = "";
            snprintf(want, sizeof want, "%s/gone (deleted)", d);
            snprintf(p, sizeof p, "/proc/self/fd/%d", u);
            check("an unlinked file's /proc link: \"(deleted)\"", u >= 0 && unlinkat(t, "gone", 0) == 0 &&
                  readlink(p, got2, sizeof got2 - 1) > 0 && strcmp(got2, want) == 0);
            if (strcmp(got2, want))
                printf("misctest: '%s'\n", got2);
            close(u);
            /* an O_PATH symlink's /proc link: the symlink, not what it names
               (systemd's xattrs on a symlink, by /proc/self/fd/N) */
            symlinkat("nowhere", t, "sl");
            int sl = openat(t, "sl", O_PATH | O_NOFOLLOW | O_CLOEXEC);
            struct stat ss;
            snprintf(p, sizeof p, "/proc/self/fd/%d", sl);
            check("an O_PATH symlink by /proc/self/fd: the symlink", sl >= 0 && stat(p, &ss) == 0 && S_ISLNK(ss.st_mode));
            close(sl);
            unlinkat(t, "sl", 0);
            close(o);
            close(f1);
            /* a read-only /proc file written by root: EIO, as Linux (systemd's
               write_string_file_verify) */
            int pv = open("/proc/version", O_WRONLY | O_CLOEXEC);
            errno = 0;
            check("/proc/version written by root: EIO", getuid() != 0 || (pv >= 0 && write(pv, "x\n", 2) == -1 && errno == EIO));
            if (pv >= 0)
                close(pv);
            close(t);
            rmdir(d);
        }
    }
    /* a trailing '/' wants a directory: "file/" ENOTDIR (stat, lstat,
       O_PATH, statx), "link/" follows the link even for lstat; and
       /proc/mounts is a link to self/mounts (O_NOFOLLOW: ELOOP) */
    {
        char d[] = "/tmp/tsXXXXXX", f[64], fs[64], l[64], ls[64], dl[64], dls[64];
        if (mkdtemp(d)) {
            snprintf(f, sizeof f, "%s/f", d);
            snprintf(fs, sizeof fs, "%s/f/", d);
            snprintf(l, sizeof l, "%s/l", d);
            snprintf(ls, sizeof ls, "%s/l/", d);
            snprintf(dl, sizeof dl, "%s/dl", d);
            snprintf(dls, sizeof dls, "%s/dl/", d);
            close(open(f, O_CREAT | O_WRONLY, 0644));
            symlink(f, l);
            symlink(d, dl);
            struct stat st;
            struct statx sx;
            errno = 0;
            check("stat \"file/\": ENOTDIR", stat(fs, &st) == -1 && errno == ENOTDIR);
            errno = 0;
            check("lstat \"file/\": ENOTDIR", lstat(fs, &st) == -1 && errno == ENOTDIR);
            errno = 0;
            check("O_PATH \"file/\": ENOTDIR", open(fs, O_PATH) == -1 && errno == ENOTDIR);
            errno = 0;
            check("statx \"file/\" nofollow: ENOTDIR",
                  statx(AT_FDCWD, fs, AT_SYMLINK_NOFOLLOW, STATX_TYPE, &sx) == -1 && errno == ENOTDIR);
            errno = 0;
            check("lstat \"link-to-file/\": ENOTDIR", lstat(ls, &st) == -1 && errno == ENOTDIR);
            check("lstat \"link-to-dir/\": the directory", lstat(dls, &st) == 0 && S_ISDIR(st.st_mode));
            check("lstat \"link-to-dir\": the link", lstat(dl, &st) == 0 && S_ISLNK(st.st_mode));
            unlink(dl);
            unlink(l);
            unlink(f);
            rmdir(d);
        }
        char t[32] = "";
        check("/proc/mounts: a link to self/mounts",
              readlink("/proc/mounts", t, sizeof t - 1) == 11 && strcmp(t, "self/mounts") == 0);
        errno = 0;
        check("/proc/mounts O_NOFOLLOW: ELOOP", open("/proc/mounts", O_RDONLY | O_NOFOLLOW) == -1 && errno == ELOOP);
        int m = open("/proc/mounts", O_RDONLY);
        check("/proc/mounts read", m >= 0 && read(m, t, 8) > 0);
        if (m >= 0)
            close(m);
    }
    /* /proc/self/status's Cpus_allowed after sched_setaffinity (systemd's
       CPUAffinity= test reads its last digit); ip_forward reads 0 or 1, and
       root writes it back as it was */
    {
        cpu_set_t one, was;
        CPU_ZERO(&one);
        CPU_SET(0, &one);
        sched_getaffinity(0, sizeof was, &was);
        check("sched_setaffinity CPU 0", sched_setaffinity(0, sizeof one, &one) == 0);
        static char st[4096];
        int sf = open("/proc/self/status", O_RDONLY);
        long sn = sf >= 0 ? read(sf, st, sizeof st - 1) : -1;
        if (sf >= 0)
            close(sf);
        st[sn > 0 ? sn : 0] = 0;
        char *ca = strstr(st, "Cpus_allowed:\t"), *cl = strstr(st, "Cpus_allowed_list:\t");
        char *nl = ca ? strchr(ca, '\n') : 0;
        check("Cpus_allowed: ends in 1", ca && nl && nl[-1] == '1' && (nl - ca < 16 || nl[-2] == '0'));
        check("Cpus_allowed_list: 0", cl && strncmp(cl + 19, "0\n", 2) == 0);
        {                               /* Umask, after Name (systemd's get_process_umask) */
            mode_t um = umask(027);
            sf = open("/proc/self/status", O_RDONLY);
            sn = sf >= 0 ? read(sf, st, sizeof st - 1) : -1;
            if (sf >= 0)
                close(sf);
            st[sn > 0 ? sn : 0] = 0;
            umask(um);
            char *u = strstr(st, "\nUmask:\t");
            check("status: Umask 0027 after Name", u && !strncmp(u + 8, "0027\n", 5) && !strncmp(st, "Name:", 5) &&
                  strchr(st, '\n') == u);
        }
        sched_setaffinity(0, sizeof was, &was);
        char fv[8] = { 0 };
        int ff = open("/proc/sys/net/ipv4/ip_forward", O_RDONLY);
        check("ip_forward: 0 or 1", ff >= 0 && read(ff, fv, sizeof fv - 1) == 2 && (fv[0] == '0' || fv[0] == '1'));
        if (ff >= 0)
            close(ff);
        if (getuid() == 0) {
            ff = open("/proc/sys/net/ipv4/conf/lo/forwarding", O_WRONLY);
            check("lo forwarding written back", ff >= 0 && write(ff, fv, 2) == 2);
            if (ff >= 0)
                close(ff);
        }
    }
    if (!bad)
        printf("misctest: ok\n");
    return bad;
}
