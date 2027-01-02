/* sysctls Alpine's stock /etc/sysctl.conf sets (ticket 0190): each is
   there, and takes what the kernel does and refuses the rest with
   EOPNOTSUPP ("what is taken is enforced"). ping_group_range is checked
   for real: a group outside it gets EACCES for a ping socket. A network
   namespace's own numbers (unprivileged ports, the local port range,
   keepalive's times, somaxconn) are each seen to do what they say. Run as root;
   prints "sysctltest: ok" last, or the checks that failed. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/uinput.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;

static void fail(const char *what)
{
    printf("sysctltest: FAIL %s (%s)\n", what, strerror(errno));
    fails++;
}

/* write v to /proc/sys/NAME: 0, or the errno */
static int put(const char *name, const char *v)
{
    char path[160];
    snprintf(path, sizeof path, "/proc/sys/%s", name);
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return errno;
    int e = write(fd, v, strlen(v)) == (ssize_t)strlen(v) ? 0 : errno;
    close(fd);
    return e;
}

static int get(const char *name, char *out, int n)
{
    char path[160];
    snprintf(path, sizeof path, "/proc/sys/%s", name);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, out, (size_t)n - 1);
    close(fd);
    if (k < 0)
        return -1;
    out[k] = 0;
    return 0;
}

/* NAME takes V (and reads it back), or refuses it with EOPNOTSUPP */
static void check(const char *name, const char *v, int taken)
{
    char what[200], back[64];
    int e = put(name, v);
    snprintf(what, sizeof what, "%s = %s: %s", name, v, taken ? "taken" : "EOPNOTSUPP");
    if (taken ? e != 0 : e != EOPNOTSUPP) {
        errno = e;
        fail(what);
        return;
    }
    if (get(name, back, sizeof back) < 0) {
        fail(what);
        return;
    }
    if (taken && strncmp(back, v, strlen(v)) != 0) {
        errno = 0;
        snprintf(what, sizeof what, "%s read back %s, not %s", name, back, v);
        fail(what);
    }
}

/* a child in group gid: may it open a ping socket? 1, 0 (EACCES), -1 (else) */
static int ping_as(gid_t gid)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, 0) || setgid(gid) || setuid(1000))
            _exit(3);
        int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
        _exit(s >= 0 ? 0 : errno == EACCES ? 1 : 2);
    }
    int st;
    if (p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st) == 0 ? 1 : WEXITSTATUS(st) == 1 ? 0 : -1;
}

/* a child of user 1000: bind to 127.0.0.1's port: 0, or the errno */
static int bind_as_user(int port)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, 0) || setgid(1000) || setuid(1000))
            _exit(255);
        int s = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(0x7F000001) };
        _exit(bind(s, (void *)&a, sizeof a) ? errno : 0);
    }
    int st;
    return p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st) ? -1 : WEXITSTATUS(st);
}

/* the numbers of a network namespace's own: in one made for it (its end
   leaves nothing behind); another has the defaults again */
static void net_numbers(void)
{
    char was[64], now[64];
    if (get("net/ipv4/ip_local_port_range", was, sizeof was) < 0 || unshare(CLONE_NEWNET)) {
        fail("a network namespace of our own");
        return;
    }
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "lo");
    q.ifr_flags = IFF_UP;
    if (ioctl(c, SIOCSIFFLAGS, &q))
        fail("lo up");
    close(c);
    /* ports without privilege */
    if (bind_as_user(80) != EACCES)
        fail("port 80 is root's");
    check("net/ipv4/ip_unprivileged_port_start", "80", 1);
    if (bind_as_user(80) != 0 || bind_as_user(79) != EACCES)
        fail("ip_unprivileged_port_start 80: 80 is anyone's, 79 is not");
    check("net/ipv4/ip_unprivileged_port_start", "0", 1);
    if (bind_as_user(1) != 0)
        fail("ip_unprivileged_port_start 0: port 1 is anyone's");
    if (put("net/ipv4/ip_unprivileged_port_start", "70000") != EINVAL)
        fail("ip_unprivileged_port_start 70000: EINVAL");
    /* the ports a socket gets that asks for none */
    check("net/ipv4/ip_local_port_range", "40000\t40003", 1);
    if (put("net/ipv4/ip_unprivileged_port_start", "50000") != EINVAL)
        fail("ip_unprivileged_port_start past the range: EINVAL");
    if (put("net/ipv4/ip_local_port_range", "5 4") != EINVAL || put("net/ipv4/ip_local_port_range", "1 65536") != EINVAL)
        fail("a range that is none: EINVAL");
    int got = 0, s[9];
    struct sockaddr_in any = { .sin_family = AF_INET }, a, to = { .sin_family = AF_INET, .sin_port = htons(9),
                                                                  .sin_addr.s_addr = htonl(0x7F000001) };
    int k = 0;
    for (; k < 4; k++) {
        socklen_t n = sizeof a;
        s[k] = socket(AF_INET, SOCK_DGRAM, 0);
        if (bind(s[k], (void *)&any, sizeof any) || getsockname(s[k], (void *)&a, &n))
            fail("a port of 40000-40003");
        else if (ntohs(a.sin_port) >= 40000 && ntohs(a.sin_port) <= 40003)
            got |= 1 << (ntohs(a.sin_port) - 40000);
    }
    if (got != 15)
        fail("each port of 40000-40003 once");
    s[k] = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(s[k], (void *)&any, sizeof any) != -1 || errno != EADDRINUSE)
        fail("none left: bind EADDRINUSE");
    if (sendto(s[k], "x", 1, 0, (void *)&to, sizeof to) != -1 || errno != EAGAIN)
        fail("none left: sendto EAGAIN");
    if (connect(s[k], (void *)&to, sizeof to) != -1 || errno != EAGAIN)
        fail("none left: connect EAGAIN");
    for (int i = 0; i <= k; i++)
        close(s[i]);
    /* keepalive's times, of a socket that has set none */
    check("net/ipv4/tcp_keepalive_time", "600", 1);
    check("net/ipv4/tcp_keepalive_intvl", "20", 1);
    check("net/ipv4/tcp_keepalive_probes", "4", 1);
    if (put("net/ipv4/tcp_keepalive_time", "0") != EINVAL)
        printf("sysctltest: tcp_keepalive_time 0 taken\n");     /* (some Linuxes do) */
    c = socket(AF_INET, SOCK_STREAM, 0);
    int v[4] = { 0, 33, 0, 0 };
    socklen_t n = sizeof(int);
    getsockopt(c, IPPROTO_TCP, TCP_KEEPIDLE, &v[0], &n);
    setsockopt(c, IPPROTO_TCP, TCP_KEEPINTVL, &v[1], sizeof(int));
    v[1] = 0;
    getsockopt(c, IPPROTO_TCP, TCP_KEEPINTVL, &v[1], &n);
    getsockopt(c, IPPROTO_TCP, TCP_KEEPCNT, &v[2], &n);
    close(c);
    if (v[0] != 600 || v[1] != 33 || v[2] != 4)
        fail("a socket's TCP_KEEPIDLE and _KEEPCNT are the sysctls', its own TCP_KEEPINTVL is kept");
    /* listen's bound */
    check("net/core/somaxconn", "7", 1);
    c = socket(AF_INET, SOCK_STREAM, 0);
    struct tcp_info i;
    memset(&i, 0, sizeof i);
    n = sizeof i;
    if (listen(c, 100) || getsockopt(c, IPPROTO_TCP, TCP_INFO, &i, &n) || i.tcpi_sacked != 7)
        fail("somaxconn 7: listen(100) is 7");
    close(c);
    if (unshare(CLONE_NEWNET) || get("net/ipv4/ip_local_port_range", now, sizeof now) < 0 || strcmp(was, now))
        fail("another namespace has the defaults");
}

/* kernel.hotplug: this program named as the helper; a uinput device
   made (an input "add" uevent); the helper's line looked for */
#define HPLOG "/tmp/sysctltest.hotplug"
static void hotplug_check(void)
{
    char self[256], back[300];
    ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1);
    if (k <= 0) {
        fail("readlink /proc/self/exe");
        return;
    }
    self[k] = 0;
    unlink(HPLOG);
    if (put("kernel/hotplug", "relative/path") != EINVAL)
        fail("kernel.hotplug: a relative path EINVAL");
    char line[300];
    snprintf(line, sizeof line, "%s\n", self);
    if (put("kernel/hotplug", line) != 0 || get("kernel/hotplug", back, sizeof back) < 0 || strcmp(back, line)) {
        fail("kernel.hotplug set and read back");
        return;
    }
    int u = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    struct uinput_setup us;
    memset(&us, 0, sizeof us);
    strcpy(us.name, "sysctltest");
    us.id.bustype = BUS_VIRTUAL;
    if (u < 0 || ioctl(u, UI_SET_EVBIT, EV_KEY) || ioctl(u, UI_SET_KEYBIT, KEY_A) || ioctl(u, UI_DEV_SETUP, &us) ||
        ioctl(u, UI_DEV_CREATE)) {
        fail("a uinput device made");
        if (u >= 0)
            close(u);
        put("kernel/hotplug", "\n");
        return;
    }
    char got[512] = "";
    for (int i = 0; i < 50 && !strstr(got, "ACTION=add"); i++) {
        usleep(100000);
        int fd = open(HPLOG, O_RDONLY);
        if (fd >= 0) {
            ssize_t n = read(fd, got, sizeof got - 1);
            got[n > 0 ? n : 0] = 0;
            close(fd);
        }
    }
    ioctl(u, UI_DEV_DESTROY);
    close(u);
    if (put("kernel/hotplug", "\n") != 0 || get("kernel/hotplug", back, sizeof back) < 0 || strcmp(back, "\n"))
        fail("kernel.hotplug emptied");
    errno = 0;
    if (!strstr(got, "ACTION=add") || !strstr(got, "uid=0"))
        fail("the hotplug helper ran for the uevent, as root");
    else
        printf("sysctltest: hotplug helper: %s", got);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (getenv("ACTION") && getenv("DEVPATH")) {        /* run as kernel.hotplug's helper */
        int fd = open(HPLOG, O_WRONLY | O_CREAT | O_APPEND, 0600);
        char b[400];
        int n = snprintf(b, sizeof b, "ACTION=%s SUBSYSTEM=%s argv1=%s uid=%d ppid=%d\n", getenv("ACTION"),
                         getenv("SUBSYSTEM") ? getenv("SUBSYSTEM") : "-", argc > 1 ? argv[1] : "-", (int)getuid(), (int)getppid());
        if (fd >= 0 && write(fd, b, (size_t)n) < 0)
            return 1;
        return 0;
    }
    /* as Alpine 3.25's /etc/sysctl.conf */
    check("net/ipv4/tcp_syncookies", "1", 1);
    check("net/ipv4/tcp_syncookies", "0", 0);
    check("net/ipv4/tcp_rfc1337", "1", 1);
    check("net/ipv4/tcp_rfc1337", "0", 1);
    char sk[16] = "";
    if (get("net/ipv4/tcp_sack", sk, sizeof sk) < 0 || sk[0] != '1')
        fail("net/ipv4/tcp_sack is not 1 by default");
    check("net/ipv4/tcp_sack", "0", 1);
    check("net/ipv4/tcp_sack", "1", 1);
    check("net/ipv4/tcp_dsack", "0", 1);
    check("net/ipv4/tcp_dsack", "1", 1);
    if (get("net/ipv4/tcp_early_retrans", sk, sizeof sk) < 0 || sk[0] != '3')
        fail("net/ipv4/tcp_early_retrans is not 3 by default");
    check("net/ipv4/tcp_early_retrans", "0", 1);
    check("net/ipv4/tcp_early_retrans", "3", 1);
    check("net/ipv4/conf/all/rp_filter", "1", 1);
    check("net/ipv4/conf/default/rp_filter", "1", 1);
    check("net/ipv4/conf/all/rp_filter", "3", 0);
    check("net/ipv4/conf/all/accept_redirects", "0", 1);
    check("net/ipv4/conf/default/accept_redirects", "1", 0);
    check("net/ipv4/conf/all/secure_redirects", "0", 1);
    check("net/ipv4/conf/default/secure_redirects", "0", 1);
    check("net/ipv4/conf/all/accept_source_route", "0", 1);
    check("net/ipv4/conf/default/accept_source_route", "0", 1);
    check("net/ipv6/conf/all/accept_redirects", "0", 1);
    check("net/ipv6/conf/default/accept_source_route", "0", 1);
    check("net/ipv6/conf/default/use_tempaddr", "2", 0);
    check("net/ipv6/conf/all/use_tempaddr", "0", 1);
    check("kernel/panic", "120", 1);
    check("kernel/panic", "0", 1);
    if (put("kernel/unprivileged_bpf_disabled", "1") != 0 || put("kernel/unprivileged_bpf_disabled", "0") != EOPNOTSUPP)
        fail("kernel.unprivileged_bpf_disabled: 1 taken, 0 refused");
    /* ping_group_range: 1000 only; a gid outside it: EACCES */
    check("net/ipv4/ping_group_range", "1000\t1000", 1);
    if (ping_as(1000) != 1)
        fail("a ping socket for group 1000 in 1000-1000");
    if (ping_as(2000) != 0)
        fail("no ping socket (EACCES) for group 2000 outside 1000-1000");
    if (put("net/ipv4/ping_group_range", "0 2147483647") != 0 || ping_as(2000) != 1)
        fail("ping_group_range back to everyone");
    if (put("net/ipv4/ping_group_range", "1 x") != EINVAL)
        fail("ping_group_range \"1 x\": EINVAL");
    hotplug_check();
    fflush(stdout);
    /* net's are CAP_NET_ADMIN's too, whoever has it (systemd-networkd) */
    pid_t na = fork();
    if (na == 0) {
        struct { uint32_t v; int pid; } h = { 0x20080522, 0 };
        uint32_t d[6] = { 1u << 12, 1u << 12, 0, 0, 0, 0 };
        prctl(PR_SET_KEEPCAPS, 1);
        _exit(!(setresuid(99, 99, 99) == 0 && put("net/ipv4/tcp_rfc1337", "1") == EACCES && syscall(SYS_capset, &h, d) == 0 &&
                put("net/ipv4/tcp_rfc1337", "1") == 0 && put("kernel/panic", "0") == EACCES));
    }
    int nst;
    if (waitpid(na, &nst, 0) != na || nst)
        fail("CAP_NET_ADMIN alone writes net's sysctls, and no other");
    pid_t p = fork();
    if (p == 0) {
        fails = 0;
        net_numbers();
        _exit(fails);
    }
    int st;
    if (waitpid(p, &st, 0) != p || st)
        fails++;
    put("net/ipv4/conf/all/rp_filter", "0");
    put("net/ipv4/conf/default/rp_filter", "0");
    put("net/ipv4/tcp_rfc1337", "0");
    {   /* integers in hex and octal, as Linux's proc_dointvec (systemd's 50-default.conf:
           kernel.sysrq = 0x01b6) */
        char old[32], now[32];
        if (get("kernel/sysrq", old, sizeof old) >= 0) {
            if (put("kernel/sysrq", "0x01b6\n") || get("kernel/sysrq", now, sizeof now) < 0 || atoi(now) != 438)
                fail("kernel.sysrq = 0x01b6");
            if (put("kernel/sysrq", "0666") || get("kernel/sysrq", now, sizeof now) < 0 || atoi(now) != 438)
                fail("kernel.sysrq = 0666");
            put("kernel/sysrq", old);
        }
        if (get("fs/mqueue/queues_max", old, sizeof old) >= 0) {   /* (root sets them: LTP's mq_open01) */
            if (put("fs/mqueue/queues_max", "1") || get("fs/mqueue/queues_max", now, sizeof now) < 0 || atoi(now) != 1)
                fail("fs.mqueue.queues_max = 1");
            put("fs/mqueue/queues_max", old);
            if (put("fs/mqueue/msg_max", "0") != EINVAL)
                fail("fs.mqueue.msg_max = 0 not EINVAL");
        }
        /* a read-only sysctl is not opened for writing, by root either: EACCES at
           the open, as Linux's sysctl_perm (it was EIO at the write or close);
           another read-only /proc file is (root's), and its write EIO */
        {
            errno = 0;
            int fd = open("/proc/sys/kernel/osrelease", O_WRONLY);
            if (fd >= 0 || errno != EACCES)
                fail("kernel.osrelease opened for writing (not EACCES)");
            if (fd >= 0)
                close(fd);
            fd = open("/proc/sys/kernel/osrelease", O_RDONLY);
            if (fd < 0)
                fail("kernel.osrelease for reading");
            else
                close(fd);
            fd = open("/proc/version", O_WRONLY);
            if (fd < 0)
                fail("/proc/version: root's open for writing");
            else {
                errno = 0;
                if (write(fd, "x", 1) != -1 || errno != EIO)
                    fail("/proc/version: a write not EIO");
                close(fd);
            }
        }
        /* vm.max_map_count: there (it was not, till 01-02: no /proc/sys/vm), Linux's
           65530, taken (Debian's systemd sets 1048576), and kept to: a child under a
           limit of 200 gets ENOMEM from mmap before 300 regions */
        if (get("vm/max_map_count", old, sizeof old) < 0 || atoi(old) != 65530) {
            fail("vm.max_map_count there, 65530");
        } else {
            if (put("vm/max_map_count", "1048576") || get("vm/max_map_count", now, sizeof now) < 0 || atoi(now) != 1048576)
                fail("vm.max_map_count = 1048576");
            if (put("vm/max_map_count", "200"))
                fail("vm.max_map_count = 200");
            pid_t c = fork();
            if (c == 0) {
                int k = 0;
                for (; k < 300; k++) {  /* (PROT_NONE between: each its own region) */
                    void *a = mmap(0, 8192, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                    if (a == MAP_FAILED)
                        _exit(errno == ENOMEM && k < 200 ? 0 : 2);
                    mprotect((char *)a + 4096, 4096, PROT_NONE);
                }
                _exit(1);
            }
            int st = 0;
            waitpid(c, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                errno = 0;
                fail("vm.max_map_count = 200 kept to (mmap ENOMEM before 200 regions)");
            }
            put("vm/max_map_count", old);
        }
    }
    if (fails)
        printf("sysctltest: %d checks failed\n", fails);
    else
        printf("sysctltest: ok\n");
    return fails != 0;
}
