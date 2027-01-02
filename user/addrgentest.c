/* Rainyday: net.ipv6.conf.NAME.addr_gen_mode and proxy_ndp, which
   systemd-networkd writes for each interface. Mode 1: an interface that
   comes up makes no link-local address; one a program gives it is used
   (and the routers are asked for from it); back to 0 makes its own.
   SIOCSIFADDR and SIOCDIFADDR on an AF_INET6 socket (ifconfig).
   A new interface starts with conf/default's. What is not done is refused,
   not taken. "addrgentest: ok". The same on Linux, which takes more. Root. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok, int got)
{
    if (!ok) {
        printf("addrgentest: FAIL %s (%d, errno %d)\n", what, got, errno);
        bad = 1;
    }
}

/* conf/NAME/what: read, or written v; what it is then, or -errno */
static int conf(const char *name, const char *what, int write_it, int v)
{
    char f[120], b[16] = "";
    snprintf(f, sizeof f, "/proc/sys/net/ipv6/conf/%s/%s", name, what);
    int fd = open(f, write_it ? O_WRONLY : O_RDONLY);
    if (fd < 0)
        return -errno;
    int n = write_it ? (int)write(fd, b, (size_t)snprintf(b, sizeof b, "%d", v)) : (int)read(fd, b, sizeof b - 1);
    int e = errno;
    close(fd);
    return n < 0 ? -e : write_it ? conf(name, what, 0, 0) : atoi(b);
}

static int tap(const char *name)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (fd < 0 || ioctl(fd, TUNSETIFF, &r))
        check("a TAP", 0, fd);
    return fd;
}

static void up(const char *name)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP;
    check("up", ioctl(s, SIOCSIFFLAGS, &r) == 0, 0);
    close(s);
}

/* the link-local addresses name has (the last one's text in a) */
static int lls(const char *name, char *a)
{
    FILE *f = fopen("/proc/net/if_inet6", "r");
    char x[40], n[20];
    int k = 0;
    while (f && fscanf(f, "%39s %*s %*s %*s %*s %19s", x, n) == 2)
        if (!strcmp(n, name) && !strncmp(x, "fe80", 4))
            k++, strcpy(a, x);
    if (f)
        fclose(f);
    return k;
}

/* ms of frames from fd: the source of a router solicitation among them? */
static int solicits(int fd, int ms, char *from)
{
    unsigned char b[2000];
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    long end = t.tv_sec * 1000 + t.tv_nsec / 1000000 + ms, now = end - ms;
    while (now < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        poll(&p, 1, (int)(end - now));
        long n = read(fd, b, sizeof b);
        if (n >= 62 && b[12] == 0x86 && b[13] == 0xDD && b[20] == 58 && b[54] == 133) {
            for (int i = 0; i < 16; i++)
                sprintf(from + 2 * i, "%02x", b[22 + i]);
            return 1;
        }
        clock_gettime(CLOCK_MONOTONIC, &t);
        now = t.tv_sec * 1000 + t.tv_nsec / 1000000;
    }
    return 0;
}

int main(void)
{
    static const char *const names[] = { "all", "default" };
    char a[40] = "", from[40] = "";
    setvbuf(stdout, 0, _IONBF, 0);
    for (int i = 0; i < 2; i++) {
        check("all, default: addr_gen_mode 0", conf(names[i], "addr_gen_mode", 0, 0) == 0, i);
        check("all, default: proxy_ndp 0", conf(names[i], "proxy_ndp", 0, 0) == 0 && conf(names[i], "proxy_ndp", 1, 0) == 0, i);
    }
    /* mode 0: its own */
    int t0 = tap("ag0"), r;
    check("ag0: 0", conf("ag0", "addr_gen_mode", 0, 0) == 0 && conf("ag0", "proxy_ndp", 1, 0) == 0, 0);
    r = conf("ag0", "proxy_ndp", 1, 1);
    check("proxy_ndp 1: taken or EOPNOTSUPP", r == 1 || r == -EOPNOTSUPP, r);
    r = conf("ag0", "addr_gen_mode", 1, 4);
    check("addr_gen_mode 4: EINVAL", r == -EINVAL, r);
    r = conf("ag0", "addr_gen_mode", 1, -1);
    check("addr_gen_mode -1: EINVAL", r == -EINVAL, r);
    up("ag0");
    solicits(t0, 1500, from);
    r = lls("ag0", a);
    check("mode 0: a link-local address", r == 1, r);
    /* mode 1, by conf/default: none, and no router asked for */
    check("default 1", conf("default", "addr_gen_mode", 1, 1) == 1, 0);
    int t1 = tap("ag1");
    check("default 0 again", conf("default", "addr_gen_mode", 1, 0) == 0, 0);
    r = conf("ag1", "addr_gen_mode", 0, 0);
    check("a new one has default's 1", r == 1, r);
    check("ag0 still 0", conf("ag0", "addr_gen_mode", 0, 0) == 0, 0);
    up("ag1");
    r = solicits(t1, 2500, from);
    check("mode 1: no router asked for with an address", !r || strspn(from, "0") == 32, r);
    r = lls("ag1", a);
    check("mode 1: no link-local address", r == 0, r);
    /* one given: used */
    int s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    struct { struct in6_addr a; unsigned plen; int index; } q = { .plen = 64, .index = (int)if_nametoindex("ag1") };
    inet_pton(AF_INET6, "fe80::77", &q.a);
    check("fe80::77 given", ioctl(s6, SIOCSIFADDR, &q) == 0, 0);
    check("... again: EEXIST", ioctl(s6, SIOCSIFADDR, &q) < 0 && errno == EEXIST, 0);
    for (int i = r = 0; i < 4 && !r; i++)
        r = solicits(t1, 2000, from) && !strcmp(from, "fe800000000000000000000000000077");
    check("a router asked for from fe80::77", r, 0);
    r = lls("ag1", a);
    check("it alone", r == 1 && !strcmp(a, "fe800000000000000000000000000077"), r);
    /* back to 0: its own too */
    check("mode 0", conf("ag1", "addr_gen_mode", 1, 0) == 0, 0);
    solicits(t1, 1500, from);
    r = lls("ag1", a);
    check("... makes its own", r == 2, r);
    check("mode 1 again", conf("ag1", "addr_gen_mode", 1, 1) == 1, 0);
    r = lls("ag1", a);
    check("... what it has stays", r == 2, r);
    check("fe80::77 taken away", ioctl(s6, SIOCDIFADDR, &q) == 0 && lls("ag1", a) == 1, 0);
    check("... again: EADDRNOTAVAIL", ioctl(s6, SIOCDIFADDR, &q) < 0 && errno == EADDRNOTAVAIL, 0);
    q.plen = 129;
    check("129 bits: EINVAL", ioctl(s6, SIOCSIFADDR, &q) < 0 && errno == EINVAL, 0);
    q.plen = 64, q.index = 9999;
    check("no such interface: ENODEV", ioctl(s6, SIOCSIFADDR, &q) < 0 && errno == ENODEV, 0);
    r = conf("ag0", "addr_gen_mode", 1, 3);
    check("addr_gen_mode 3: taken or EOPNOTSUPP", r == 3 || r == -EOPNOTSUPP, r);
    close(s6), close(t0), close(t1);
    printf("addrgentest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
