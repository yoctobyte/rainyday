/* Rainyday: Ethernet bridges (ticket 0166, libvirt's virbr0). br0 made by
   netlink (ip link add br0 type bridge), two TAPs its ports (IFLA_MASTER:
   ip link set tapN master br0), all up. A broadcast written to tap0 comes
   out of tap1 only; a frame from tap1 to tap0's sender's MAC (learned)
   out of tap0 only; one to a MAC never seen floods (tap0). br0 with
   10.77.0.1/24 answers an ARP request in by tap0, out of tap0 only. A
   dump shows tap0's IFLA_MASTER. Released (nomaster), tap0 no longer
   gets the flood. Then the brctl ioctls: SIOCBRADDBR br1, SIOCBRADDIF
   tap1, SIOCBRDELBR br1 (tap1 let go); ip link del br0. libvirt's
   sysfs setting (bridge/forward_delay) is taken. Needs root.
   Prints "brtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sockios.h>
#include <linux/pkt_sched.h>
#include <linux/pkt_cls.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("brtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int nl;

static int add(char *b, int at, int type, const void *data, int len)
{
    struct rtattr *a = (struct rtattr *)(b + at);
    a->rta_type = (unsigned short)type;
    a->rta_len = (unsigned short)RTA_LENGTH(len);
    memcpy(RTA_DATA(a), data, (size_t)len);
    return at + RTA_ALIGN(a->rta_len);
}

static int br_type, br_len;             /* link_req: a bridge's setting with it (br_len 0: none) */
static uint32_t br_val;

/* a link request: name, an optional kind, master (-1: none given), up; its ack's error */
static int link_req(int type, int flags, const char *name, const char *kind, int master, int up)
{
    char b[512] __attribute__((aligned(4)));
    memset(b, 0, sizeof b);
    struct nlmsghdr *h = (void *)b;
    struct ifinfomsg *i = NLMSG_DATA(h);
    i->ifi_family = AF_UNSPEC;
    i->ifi_change = up >= 0 ? IFF_UP : 0;
    i->ifi_flags = up > 0 ? IFF_UP : 0;
    int at = NLMSG_LENGTH(sizeof *i);
    at = add(b, at, IFLA_IFNAME, name, (int)strlen(name) + 1);
    if (kind) {
        struct rtattr *li = (struct rtattr *)(b + at);
        int start = at;
        at = add(b, at, IFLA_LINKINFO | NLA_F_NESTED, "", 0);
        at = add(b, at, IFLA_INFO_KIND, kind, (int)strlen(kind));
        if (br_len) {                   /* (one setting of the bridge's) */
            struct rtattr *da = (struct rtattr *)(b + at);
            int ds = at;
            at = add(b, at, IFLA_INFO_DATA | NLA_F_NESTED, "", 0);
            at = add(b, at, br_type, &br_val, br_len);
            da->rta_len = (unsigned short)(at - ds);
        }
        li->rta_len = (unsigned short)(at - start);
    }
    if (master >= 0) {
        uint32_t m = (uint32_t)master;
        at = add(b, at, IFLA_MASTER, &m, 4);
    }
    h->nlmsg_len = (unsigned)at;
    h->nlmsg_type = (unsigned short)type;
    h->nlmsg_flags = (unsigned short)(NLM_F_REQUEST | NLM_F_ACK | flags);
    h->nlmsg_seq = 1;
    if (send(nl, b, (size_t)at, 0) != at)
        return -999;
    char r[1024] __attribute__((aligned(4)));
    long n = recv(nl, r, sizeof r, 0);
    struct nlmsghdr *rh = (void *)r;
    if (n < (long)sizeof *rh || rh->nlmsg_type != NLMSG_ERROR)
        return -998;
    return ((struct nlmsgerr *)NLMSG_DATA(rh))->error;
}

/* a tc request on ifindex: parent, handle, a kind, an optional nested
   TCA_OPTIONS holding one attribute (otype, odata); its ack's error */
static int tc_req(int type, int flags, int ifindex, uint32_t parent, uint32_t handle, const char *kind,
                  int otype, const void *odata, int olen)
{
    char b[512] __attribute__((aligned(4)));
    memset(b, 0, sizeof b);
    struct nlmsghdr *h = (void *)b;
    struct tcmsg *t = NLMSG_DATA(h);
    t->tcm_ifindex = ifindex;
    t->tcm_parent = parent;
    t->tcm_handle = handle;
    int at = NLMSG_LENGTH(sizeof *t);
    at = add(b, at, TCA_KIND, kind, (int)strlen(kind) + 1);
    if (otype) {
        struct rtattr *o = (struct rtattr *)(b + at);
        int start = at;
        at = add(b, at, TCA_OPTIONS | NLA_F_NESTED, "", 0);
        at = add(b, at, otype, odata, olen);
        o->rta_len = (unsigned short)(at - start);
    }
    h->nlmsg_len = (unsigned)at;
    h->nlmsg_type = (unsigned short)type;
    h->nlmsg_flags = (unsigned short)(NLM_F_REQUEST | NLM_F_ACK | flags);
    if (send(nl, b, (size_t)at, 0) != at)
        return -999;
    char r[1024] __attribute__((aligned(4)));
    long n = recv(nl, r, sizeof r, 0);
    struct nlmsghdr *rh = (void *)r;
    if (n < (long)sizeof *rh || rh->nlmsg_type != NLMSG_ERROR)
        return -998;
    return ((struct nlmsgerr *)NLMSG_DATA(rh))->error;
}

static int tap(const char *name)
{
    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (fd < 0 || ioctl(fd, TUNSETIFF, &r) < 0)
        return -1;
    return fd;
}

static void drain(int fd)
{
    char b[2048];
    while (read(fd, b, sizeof b) > 0)
        ;
}

/* the next frame of type (an EtherType) on fd within ms; its length, or 0 */
static int next(int fd, uint16_t type, uint8_t *b, int ms)
{
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, ms) <= 0)
            return 0;
        int n = (int)read(fd, b, 2048);
        if (n >= 14 && (b[12] << 8 | b[13]) == type)
            return n;
    }
}

static const uint8_t A[6] = { 0x02, 0, 0, 0, 0, 0xA }, B[6] = { 0x02, 0, 0, 0, 0, 0xB },
                     Z[6] = { 0x02, 0, 0, 0, 0, 0xEE }, ALL[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static void put(int fd, const uint8_t *dst, const uint8_t *src, uint8_t tag)
{
    uint8_t f[60];
    memset(f, 0, sizeof f);
    memcpy(f, dst, 6);
    memcpy(f + 6, src, 6);
    f[12] = 0x88, f[13] = 0xB5;         /* (local experimental: no stack takes it) */
    f[14] = tag;
    write(fd, f, sizeof f);
}

static int got(int fd, uint8_t tag)
{
    uint8_t b[2048];
    int n;
    while ((n = next(fd, 0x88B5, b, 300)))
        if (b[14] == tag)
            return 1;
    return 0;
}

int main(void)
{
    nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    int t0 = tap("brt0"), t1 = tap("brt1");
    check("taps", nl >= 0 && t0 >= 0 && t1 >= 0);
    int r = link_req(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, "br0", "bridge", -1, -1);
    check("ip link add br0 type bridge", r == 0);
    check("again: EEXIST", link_req(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, "br0", "bridge", -1, -1) == -EEXIST);
    int br = (int)if_nametoindex("br0");
    check("br0 has an index", br > 0);
    check("brt0 master br0", link_req(RTM_SETLINK, 0, "brt0", 0, br, 1) == 0);
    check("brt1 master br0", link_req(RTM_SETLINK, 0, "brt1", 0, br, 1) == 0);
    check("br0 a port of br0: refused", link_req(RTM_SETLINK, 0, "br0", 0, br, -1) != 0);
    check("br0 up", link_req(RTM_SETLINK, 0, "br0", 0, -1, 1) == 0);
    struct ifreq ir;
    memset(&ir, 0, sizeof ir);
    strcpy(ir.ifr_name, "br0");
    check("a setlink with no flags and no mask leaves it up", link_req(RTM_SETLINK, 0, "br0", 0, -1, -1) == 0 &&
          ioctl(nl, SIOCGIFFLAGS, &ir) == 0 && (ir.ifr_flags & IFF_UP));
    if (access("/sys/class/net", F_OK) != 0) {     /* (sysfs where the run has none) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
    }
    /* a setting by netlink is told by sysfs; one not done here is refused
       (Linux does them: these two lines are ours) */
    char sv0[16] = "";
    br_type = IFLA_BR_FORWARD_DELAY, br_len = 4, br_val = 400;
    check("forward_delay by netlink", link_req(RTM_NEWLINK, 0, "br0", "bridge", -1, -1) == 0);
    int s0 = open("/sys/class/net/br0/bridge/forward_delay", O_RDONLY);
    check("... sysfs tells it", read(s0, sv0, sizeof sv0 - 1) == 4 && !strcmp(sv0, "400\n"));
    close(s0);
    uint8_t on = 1;
    br_type = IFLA_BR_VLAN_FILTERING, br_len = 1;
    memcpy(&br_val, &on, 1);
    check("vlan_filtering 1 refused", link_req(RTM_NEWLINK, 0, "br0", "bridge", -1, -1) == -EOPNOTSUPP);
    check("... and no bridge made with it", link_req(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, "br9", "bridge", -1, -1) == -EOPNOTSUPP &&
          access("/sys/class/net/br9", F_OK) != 0);
    br_len = 0;
    s0 = open("/sys/class/net/br0/bridge/vlan_filtering", O_WRONLY);
    check("... by sysfs too", write(s0, "1\n", 2) == -1 && errno == EOPNOTSUPP);
    close(s0);
    int sf = open("/sys/class/net/br0/bridge/forward_delay", O_RDWR);
    char sv[16] = "";
    check("sysfs forward_delay written", sf >= 0 && write(sf, "0\n", 2) == 2);
    check("... read back 0", pread(sf, sv, sizeof sv - 1, 0) == 2 && sv[0] == '0');
    close(sf);
    usleep(100000);
    drain(t0), drain(t1);

    put(t0, ALL, A, 1);
    check("a broadcast from tap0 out of tap1", got(t1, 1));
    check("... not back out of tap0", !got(t0, 1));
    put(t1, A, B, 2);
    check("to A (learned behind tap0): out of tap0", got(t0, 2));
    check("... not out of tap1", !got(t1, 2));
    put(t1, Z, B, 3);
    check("to a MAC not seen: flooded to tap0", got(t0, 3));

    /* br0's own address: an ARP request in by tap0 is answered out of tap0 */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "br0");
    struct sockaddr_in *sa = (void *)&q.ifr_addr;
    sa->sin_family = AF_INET;
    sa->sin_addr.s_addr = inet_addr("10.77.0.1");
    check("br0 10.77.0.1", ioctl(s, SIOCSIFADDR, &q) == 0);
    sa->sin_addr.s_addr = inet_addr("255.255.255.0");
    check("br0 /24", ioctl(s, SIOCSIFNETMASK, &q) == 0);
    drain(t0), drain(t1);
    uint8_t f[60], b[2048];
    memset(f, 0, sizeof f);
    memcpy(f, ALL, 6);
    memcpy(f + 6, A, 6);
    f[12] = 0x08, f[13] = 0x06;
    uint8_t arp[28] = { 0, 1, 8, 0, 6, 4, 0, 1 };
    memcpy(arp + 8, A, 6);
    arp[14] = 10, arp[15] = 77, arp[16] = 0, arp[17] = 2;
    arp[24] = 10, arp[25] = 77, arp[26] = 0, arp[27] = 1;
    memcpy(f + 14, arp, 28);
    write(t0, f, sizeof f);
    int n = next(t0, 0x0806, b, 1000);
    check("br0 answers ARP by tap0", n >= 42 && b[21] == 2 && memcmp(b, A, 6) == 0);
    check("... and the request went on to tap1", next(t1, 0x0806, b, 300) && b[21] == 1);
    check("... the answer not to tap1", !next(t1, 0x0806, b, 300));

    /* the dump: brt0's IFLA_MASTER */
    struct { struct nlmsghdr h; struct ifinfomsg i; } dq;
    memset(&dq, 0, sizeof dq);
    dq.h.nlmsg_len = sizeof dq;
    dq.h.nlmsg_type = RTM_GETLINK;
    dq.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    dq.i.ifi_family = AF_UNSPEC;
    send(nl, &dq, sizeof dq, 0);
    int master = 0, kind = 0, done = 0, t0i = (int)if_nametoindex("brt0");
    static char db[65536] __attribute__((aligned(4)));
    while (!done) {
        long m = recv(nl, db, sizeof db, 0);
        if (m <= 0)
            break;
        for (struct nlmsghdr *h = (void *)db; NLMSG_OK(h, m); h = NLMSG_NEXT(h, m)) {
            if (h->nlmsg_type == NLMSG_DONE) {
                done = 1;
                break;
            }
            struct ifinfomsg *i = NLMSG_DATA(h);
            int len = (int)IFLA_PAYLOAD(h);
            for (struct rtattr *a = IFLA_RTA(i); RTA_OK(a, len); a = RTA_NEXT(a, len)) {
                if (i->ifi_index == t0i && a->rta_type == IFLA_MASTER)
                    master = *(int *)RTA_DATA(a) == br;
                if (i->ifi_index == br && (a->rta_type & 0x3fff) == IFLA_LINKINFO) {
                    struct rtattr *k = RTA_DATA(a);
                    kind = k->rta_type == IFLA_INFO_KIND && strcmp(RTA_DATA(k), "bridge") == 0;
                }
            }
        }
    }
    check("dump: brt0's master br0", master);
    check("dump: br0's kind bridge", kind);

    /* tc, as libvirt's network: an htb root (no classes: nothing shaped), a u32 filter with a csum action */
    uint32_t glob[5] = { 3, 10, 2, 0, 0 };     /* struct tc_htb_glob: version 3, defcls 2 */
    check("tc qdisc add dev br0 root handle 1: htb default 2",
          tc_req(RTM_NEWQDISC, NLM_F_CREATE | NLM_F_EXCL, br, TC_H_ROOT, 0x10000, "htb", 2 /* TCA_HTB_INIT */, glob, sizeof glob) == 0);
    check("... again: EEXIST",
          tc_req(RTM_NEWQDISC, NLM_F_CREATE | NLM_F_EXCL, br, TC_H_ROOT, 0x10000, "htb", 2, glob, sizeof glob) == -EEXIST);
    check("an htb class (a rate): EOPNOTSUPP", tc_req(RTM_NEWTCLASS, NLM_F_CREATE, br, 0x10000, 0x10001, "htb", 0, 0, 0) == -EOPNOTSUPP);
    check("a tbf root: EOPNOTSUPP", tc_req(RTM_NEWQDISC, NLM_F_CREATE, t0i, TC_H_ROOT, 0x10000, "tbf", 0, 0, 0) == -EOPNOTSUPP);
    {
        char act[64] __attribute__((aligned(4)));
        memset(act, 0, sizeof act);
        int at = add(act, 0, 1 | NLA_F_NESTED, "", 0);     /* action 1 */
        at = add(act, at, TCA_ACT_KIND, "csum", 5);
        ((struct rtattr *)act)->rta_len = (unsigned short)at;
        check("a u32 filter, action csum", tc_req(RTM_NEWTFILTER, NLM_F_CREATE, br, 0x10000, 0, "u32", 7 /* TCA_U32_ACT */, act, at) == 0);
        memcpy(act + 8, "drop", 5);
        check("a u32 filter, another action: EOPNOTSUPP",
              tc_req(RTM_NEWTFILTER, NLM_F_CREATE, br, 0x10000, 0, "u32", 7, act, at) == -EOPNOTSUPP);
    }
    struct { struct nlmsghdr h; struct tcmsg t; } qq;
    memset(&qq, 0, sizeof qq);
    qq.h.nlmsg_len = sizeof qq;
    qq.h.nlmsg_type = RTM_GETQDISC;
    qq.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    send(nl, &qq, sizeof qq, 0);
    int htb = 0;
    for (done = 0; !done;) {
        long m = recv(nl, db, sizeof db, 0);
        if (m <= 0)
            break;
        for (struct nlmsghdr *h = (void *)db; NLMSG_OK(h, m); h = NLMSG_NEXT(h, m)) {
            if (h->nlmsg_type == NLMSG_DONE) {
                done = 1;
                break;
            }
            struct tcmsg *t = NLMSG_DATA(h);
            struct rtattr *a = (void *)((char *)t + NLMSG_ALIGN(sizeof *t));
            if (t->tcm_ifindex == br && t->tcm_handle == 0x10000 && a->rta_type == TCA_KIND && strcmp(RTA_DATA(a), "htb") == 0)
                htb = 1;
        }
    }
    check("tc qdisc show: br0's htb 1:", htb);
    check("tc qdisc del dev br0 root", tc_req(RTM_DELQDISC, 0, br, TC_H_ROOT, 0, "htb", 0, 0, 0) == 0);

    check("brt0 nomaster", link_req(RTM_SETLINK, 0, "brt0", 0, 0, -1) == 0);
    drain(t0), drain(t1);
    put(t1, ALL, B, 4);
    check("released: tap0 not flooded", !got(t0, 4));

    /* brctl's way */
    check("SIOCBRADDBR br1", ioctl(s, SIOCBRADDBR, "br1") == 0);
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "br1");
    q.ifr_ifindex = (int)if_nametoindex("brt1");
    check("SIOCBRADDIF br1 brt1: EBUSY (br0's)", ioctl(s, SIOCBRADDIF, &q) < 0 && errno == EBUSY);
    check("ip link del br0", link_req(RTM_DELLINK, 0, "br0", 0, -1, -1) == 0);
    check("br0 gone", if_nametoindex("br0") == 0);
    check("SIOCBRADDIF br1 brt1", ioctl(s, SIOCBRADDIF, &q) == 0);
    check("SIOCBRDELBR br1", ioctl(s, SIOCBRDELBR, "br1") == 0);
    check("brt1 free again", link_req(RTM_SETLINK, 0, "brt1", 0, 0, -1) == 0);
    check("ip link del brt1 (a TAP)", link_req(RTM_DELLINK, 0, "brt1", 0, -1, -1) == 0 && !if_nametoindex("brt1"));
    if (!bad)
        printf("brtest: ok\n");
    return bad;
}
