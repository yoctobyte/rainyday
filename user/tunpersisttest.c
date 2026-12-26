/* Rainyday: persistent TUN and TAP interfaces (ticket 0197): TUNSETPERSIST
   keeps one past its file (its link then down), TUNSETIFF by its name takes
   it again (with what was set: its address, owner and mode), not while a
   file has it (EBUSY), not as the other kind (EINVAL), not when a new one
   was asked for (IFF_TUN_EXCL: EBUSY); its owner without CAP_NET_ADMIN, and
   nobody else; a frame through it after that; gone by TUNSETPERSIST 0, and
   by RTM_DELLINK with and without a file. Needs root. Prints
   "tunpersisttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; printf("tunpersisttest: FAIL %s (errno %d)\n", what, e_); bad = 1; } } while (0)

static int get(const char *name, int flags)     /* a descriptor, or -errno */
{
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = (short)flags;
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    if (ioctl(fd, TUNSETIFF, &r) == 0)
        return fd;
    int e = errno;
    close(fd);
    return -e;
}

static int sock;
static int ifr(unsigned long req, const char *name, struct ifreq *r)
{
    strcpy(r->ifr_name, name);
    return ioctl(sock, req, r);
}

static int running(const char *name)
{
    struct ifreq r;
    memset(&r, 0, sizeof r);
    return ifr(SIOCGIFFLAGS, name, &r) == 0 && (r.ifr_flags & IFF_RUNNING) != 0;
}

static int dellink(const char *name)
{
    struct { struct nlmsghdr h; struct ifinfomsg i; char pad[1024]; } m;
    memset(&m, 0, sizeof m);
    m.h.nlmsg_len = NLMSG_LENGTH(sizeof m.i);
    m.h.nlmsg_type = RTM_DELLINK;
    m.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    m.i.ifi_index = (int)if_nametoindex(name);
    int nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE), r = -1;
    if (send(nl, &m, m.h.nlmsg_len, 0) > 0 && recv(nl, &m, sizeof m, 0) > 0 && m.h.nlmsg_type == NLMSG_ERROR)
        r = ((struct nlmsgerr *)NLMSG_DATA(&m.h))->error;
    close(nl);
    return r;
}

static int as_user(int uid, const char *name)   /* TUNSETIFF by uid without capabilities: 0 or an errno */
{
    pid_t p = fork();
    if (p == 0) {
        if (setgid((gid_t)uid) || setuid((uid_t)uid))
            _exit(99);
        int fd = get(name, IFF_TAP | IFF_NO_PI);
        _exit(fd >= 0 ? 0 : -fd);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(void)
{
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    int fd = get("keep0", IFF_TAP | IFF_NO_PI | IFF_TUN_EXCL);
    CHECK(fd >= 0, "a new TAP, IFF_TUN_EXCL");
    if (fd < 0)
        return 1;
    CHECK(ioctl(fd, TUNSETOWNER, 1234UL) == 0, "TUNSETOWNER");
    CHECK(ioctl(fd, TUNSETPERSIST, 1UL) == 0, "TUNSETPERSIST 1");
    struct ifreq a, b, r;
    memset(&a, 0, sizeof a), memset(&b, 0, sizeof b), memset(&r, 0, sizeof r);
    CHECK(ifr(SIOCGIFHWADDR, "keep0", &a) == 0, "its MAC");
    r.ifr_flags = IFF_UP;
    CHECK(ifr(SIOCSIFFLAGS, "keep0", &r) == 0 && running("keep0"), "up and running");
    CHECK(get("keep0", IFF_TAP | IFF_NO_PI) == -EBUSY, "a second file: EBUSY");
    unsigned idx = if_nametoindex("keep0");
    close(fd);
    CHECK(if_nametoindex("keep0") == idx, "there after the close");
    CHECK(!running("keep0"), "without its link");

    CHECK(get("keep0", IFF_TAP | IFF_NO_PI | IFF_TUN_EXCL) == -EBUSY, "IFF_TUN_EXCL of one there: EBUSY");
    CHECK(get("keep0", IFF_TUN | IFF_NO_PI) == -EINVAL, "as a TUN: EINVAL");
    CHECK(as_user(1235, "keep0") == EPERM, "another user: EPERM");
    CHECK(as_user(1234, "keep0") == 0, "its owner attaches");
    CHECK(as_user(1234, "keep1") == EPERM, "its owner makes no new one");
    CHECK(if_nametoindex("keep0") == idx, "there after that too");

    fd = get("keep0", IFF_TAP | IFF_NO_PI);
    CHECK(fd >= 0 && running("keep0"), "attached again, running");
    CHECK(ifr(SIOCGIFHWADDR, "keep0", &b) == 0 && !memcmp(a.ifr_hwaddr.sa_data, b.ifr_hwaddr.sa_data, 6), "the same MAC");
    memset(&r, 0, sizeof r);
    CHECK(ioctl(fd, TUNGETIFF, &r) == 0 && (r.ifr_flags & 0x0800), "TUNGETIFF: IFF_PERSIST");
    static const char none[IFNAMSIZ];
    CHECK(memcmp(r.ifr_name + strlen(r.ifr_name), none, IFNAMSIZ - strlen(r.ifr_name)) == 0, "TUNGETIFF: nothing after the name");
    char junk[2048];
    while (read(fd, junk, sizeof junk) > 0) {
    }
    int ps = socket(AF_PACKET, SOCK_RAW, 0);
    struct { unsigned short family, proto; int index; unsigned short hatype; unsigned char type, halen, addr[8]; }
        to = { AF_PACKET, 0x3434, (int)idx, 0, 0, 6, { 0 } };
    char frame[60] = "\xff\xff\xff\xff\xff\xff\x02\x01\x01\x01\x01\x01\x34\x34persist";
    CHECK(sendto(ps, frame, sizeof frame, 0, (struct sockaddr *)&to, sizeof to) == sizeof frame, "a frame sent out");
    int got = 0;
    for (int i = 0; i < 20 && !got; i++) {      /* (IPv6's own may come between) */
        struct pollfd p = { fd, POLLIN, 0 };
        got = poll(&p, 1, 500) == 1 && read(fd, junk, sizeof junk) >= 21 && !memcmp(junk + 14, "persist", 7);
    }
    CHECK(got, "... read from the new file");
    CHECK(ioctl(fd, TUNSETPERSIST, 0UL) == 0, "TUNSETPERSIST 0");
    close(fd);
    CHECK(!if_nametoindex("keep0"), "gone with its file");

    fd = get("keep2", IFF_TUN);
    CHECK(fd >= 0 && ioctl(fd, TUNSETPERSIST, 1UL) == 0, "a persistent TUN");
    close(fd);
    CHECK(dellink("keep2") == 0 && !if_nametoindex("keep2"), "RTM_DELLINK of it, no file");
    fd = get("keep3", IFF_TAP);
    CHECK(fd >= 0 && dellink("keep3") == 0 && !if_nametoindex("keep3"), "RTM_DELLINK under its file");
    CHECK(read(fd, junk, sizeof junk) == -1 && errno == EBADFD, "that file: EBADFD");
    CHECK(ioctl(fd, TUNSETPERSIST, 1UL) == -1 && errno == EBADFD, "... for ioctls too");
    close(fd);
    if (!bad)
        printf("tunpersisttest: ok\n");
    return bad;
}
