/* Rainyday: BSD sockets over the IPv4 stack. */
#ifndef RAINYDAY_SOCKET_H
#define RAINYDAY_SOCKET_H

#include <stdint.h>
#include <stddef.h>
#include "../fs.h"

#define AF_UNIX  1
#define AF_INET  2
#define AF_NETLINK 16
#define AF_PACKET  17

#define SOCK_STREAM   1
#define SOCK_DGRAM    2
#define SOCK_RAW      3
#define SOCK_SEQPACKET 5
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC  02000000

struct sockaddr_in_k {
    uint16_t family;
    uint16_t port;              /* network order */
    uint32_t addr;              /* network order */
    uint8_t zero[8];
};

/* AF_UNIX: descriptors in flight (SCM_RIGHTS), the files held until the
   receiver takes them; on a stream, at the byte offset their send began */
struct file;
struct urights {
    struct urights *next;
    uint64_t at;
    uint64_t end;               /* (streams) where the send that carried them ends: a read
                                   with them stops there, as Linux's (dbus-broker gives
                                   them to the message the read's last byte is in) */
    int n;
    int charged;                /* counted against uid's descriptors in flight */
    uint32_t uid;               /* the sender's real uid */
    struct file *f[];
};

struct credmark {                /* a stream's bytes from offset at on: written by this one */
    struct credmark *next;
    uint64_t at;
    int32_t pid;
    uint32_t uid, gid;
};

#define RQ_MAX 64                /* datagrams a socket keeps waiting, more if they are small (rq_full), SO_RCVBUF's worth if it was set */
#define RQ_BYTES 212992          /* net.core.rmem_default and rmem_max, Linux's */
#define NL_UNREAD (1u << 20)     /* answers unread past this: no more requests taken (ENOBUFS) */
#define NL_MOST  (4u << 20)      /* a netlink message: a ruleset of thousands is one; 212960 without CAP_NET_ADMIN */
#define RQ_COST  512             /* what a datagram counts besides its bytes (Linux's skb: as much or more) */

/* the options that are one number each (sockopt.c's table: what 0 stands for, and who heeds them) */
struct sockopts {
    int32_t debug, keepalive, oobinline, no_check, priority, reuseport, rcvlowat, passsec, busy_poll, incoming_cpu;
    int32_t linger, linger_s, bindif, stamp;    /* SO_LINGER; the interface it is bound to; which SO_TIMESTAMP* */
    int32_t ucif4, ucif6;       /* IP_UNICAST_IF, IPV6_UNICAST_IF: a datagram to one host leaves there, where nothing else says */
    int32_t tos, ttl, pktinfo, recvttl, recvtos, freebind, late_port, retopts;
    int32_t pktinfo6, recvhlim6, recvtclass6, tclass6, autoflow, addrpref;
    int32_t mcttl, mcnoloop, mcnotall, mcnoloop6;   /* (the last three: 1 where the option is 0) */
    int32_t nodelay, cork, maxseg, keepidle, keepintvl, keepcnt, syncnt, defer, user_timeout;
};

struct dgram {
    struct dgram *next;
    struct urights *rights;     /* AF_UNIX: what came with it (else unused) */
    uint32_t src;               /* host order */
    uint16_t sport;
    uint16_t len;
    struct socket *from;        /* AF_UNIX: the sender */
    uint8_t mac[6];             /* AF_PACKET: the sender's address, */
    uint8_t pkttype, ifindex;   /* for whom the frame was, the interface */
    uint8_t namelen;            /* AF_UNIX: the sender's name, after the data (0: it has none) */
    uint8_t is6;                /* UDP over IPv6: src6 the sender (scope: its interface) */
    uint8_t src6[16];
    uint32_t scope6;
    uint16_t eproto;            /* and its Ethernet type */
    uint32_t nl_port, nl_groups;   /* AF_NETLINK: the sender (0: the kernel), the group it went to */
    int32_t cr_pid;             /* and its credentials (SCM_CREDENTIALS) */
    uint32_t cr_uid, cr_gid;
    int rx_if;                  /* IP: the interface it came in on, its TTL, TOS and destination (recvmsg's) */
    uint8_t rx_ttl, rx_tos, rx_dst[16];
    int64_t at_sec, at_ns;      /* when (SO_TIMESTAMP) */
    uint8_t data[];
};

struct tcb;

struct inode;

/* sockopt.c */
long sockopt_set(struct socket *s, int level, int opt, uint64_t val, uint64_t len);
long sockopt_get(struct socket *s, int level, int opt, uint64_t val, uint32_t len, uint64_t lenp);
int sockopt_num(struct socket *s, int level, int opt);  /* what it is set to, or its default */
void tcp_opts_changed(struct socket *s);
void tcp_quickack(struct socket *s, int on);
void mc4_leave_all(struct socket *s);   /* (at its close) */
int tcp_mss_now(struct socket *s, int otherwise);
/* around a send of s's: its mark, cgroup, TTL, TOS and interface */
uint32_t sock_tx_begin(struct socket *s, uint32_t dst);     /* (the source address) */
void sock_tx_end(void);
/* two sockets may have one port: SO_REUSEPORT on both, one user's */
int sock_shares(const struct socket *a, const struct socket *b);

/* a sleep on chan of a call that receives (accepts) or sends (connects)
   on s: 0 (look again), -EINTR, or -EAGAIN: SO_RCVTIMEO's or SO_SNDTIMEO's
   time is over. *until: 0 when the call began */
struct socket;
#define SK_RDHUP 0x2000                 /* POLLRDHUP, EPOLLRDHUP: no more comes (shut down here, or by the peer) */
int sock_wait(struct socket *s, void *chan, uint64_t *until, int sends);

struct socket {
    int polled;                 /* sock_poll looked at it since the last poll wakeup (sock_poll_wake) */
    uint32_t uid;               /* who made it (ip rule uidrange) */
    uint32_t mark;              /* SO_MARK: policy routing's fwmark */
    uint8_t v6, v6only, ghost;  /* AF_INET6; IPV6_V6ONLY; bound to :: so: IPv6 alone, no IPv4 port */
    uint8_t in6;                /* AF_INET6 with IPv6 endpoints (lip6, rip6), not IPv4's (lip, rip) */
    uint8_t lip6[16], rip6[16]; /* (0165) */
    uint32_t scope6;            /* a link-local peer's interface (sin6_scope_id) */
    int hlim6;                  /* IPV6_UNICAST_HOPS (0: the default) */
    uint32_t icmp6_filter[8];   /* ICMP6_FILTER: a set bit blocks that type (raw ICMPv6) */
    struct { uint8_t g[16]; int index; uint8_t used; } mc6[8];  /* IPV6_JOIN_GROUP's (index 0: any) */
    uint8_t pmtudisc4, pmtudisc6, dontfrag6;   /* IP_MTU_DISCOVER, IPV6_MTU_DISCOVER, IPV6_DONTFRAG */
    int csum6;                  /* IPV6_CHECKSUM: a raw socket's checksum offset (-1: none) */
    int mcif6, mchops6;         /* IPV6_MULTICAST_IF, IPV6_MULTICAST_HOPS (-1 then: 1, the default) */
    int async, owner;           /* O_ASYNC (FIOASYNC) on a file of it; F_SETOWN's: SIGIO at a wakeup */
    int sigio;                  /* F_SETSIG's signal in its place (0: SIGIO) */
    uint64_t id;                /* its number: socket:[id], /proc/net's inode, fstat's st_ino */
    struct inode *lock_ip;      /* what fcntl and flock locks are on (fs/lock.c), once locked */
    struct ns *net;             /* its network namespace (held): where it was made */
    struct cgroup *cg;          /* the cgroup it was made in (held): whose packet programs are asked (0206) */
    uint32_t nl_groups;         /* AF_NETLINK: the multicast groups it listens to (bind) */
    int reuseaddr;              /* SO_REUSEADDR: a stream bind shares the port with others' not listening */
    int broadcast;              /* SO_BROADCAST: a UDP socket may send to a broadcast address */
    struct anon_own own;        /* whose it is, and its mode (0777; fchmod's: a UNIX socket's name gets it) */
    int passcred;               /* SO_PASSCRED: each datagram's sender in SCM_CREDENTIALS */
    int nl_strict;              /* NETLINK_GET_STRICT_CHK: dumps filtered as asked, bad requests refused */
    int nl_pktinfo;             /* NETLINK_PKTINFO: each message's group in a control message */
    int domain;                 /* AF_INET or AF_UNIX */
    int type, proto;
    uint32_t lip, rip;          /* host order; lip 0: any */
    uint16_t lport, rport;      /* host order */
    int connected;
    int err;                    /* pending error (positive errno), for SO_ERROR */
    int shut_rd, shut_wr;
    /* datagrams (UDP, ICMP) */
    struct dgram *rq_head, *rq_tail;
    int rq_count;
    uint64_t rq_bytes;          /* (each with RQ_COST) */
    uint32_t rcvbuf;            /* SO_RCVBUF as Linux keeps it, doubled (0: not set) */
    uint8_t nl_quiet;           /* NETLINK_NO_ENOBUFS */
    uint8_t nl_lost;            /* AF_NETLINK: a message did not fit; none is queued until the queue is read (Linux's congested) */
    uint8_t nl_answer;          /* what is delivered is an answer to its request (nl_answer) */
    /* stream */
    struct tcb *tcb;            /* the connection */
    int listening, backlog, nq;
    struct tcb *acceptq;        /* established, not yet accepted */
    struct socket *next;        /* all sockets */
    /* AF_UNIX (unix.c) */
    struct socket *peer;        /* the other end; for datagrams, where send goes */
    int peer_gone;              /* the peer closed or stopped writing */
    int peer_pid, owner_pid;    /* SO_PEERCRED; who listens */
    uint32_t peer_uid, peer_gid, owner_uid, owner_gid;
    int peer_ngroups, owner_ngroups;    /* (unix) their supplementary groups then: SO_PEERGROUPS */
    uint32_t peer_groups[32], owner_groups[32];
    char *ring;                 /* stream: bytes for us to read */
    uint64_t rhead, rtail;
    struct urights *rights;     /* stream: descriptors sent with them, by offset */
    struct credmark *cmarks;    /* stream: who wrote from each offset on (SCM_CREDENTIALS) */
    int ncmarks;
    struct socket *acc_head, *acc_tail, *acc_next;  /* connections to accept */
    struct inode *uinode;       /* bound to this socket file */
    char *gone_name;            /* a peer that closed: its name (gone_len of it; 0: none) */
    uint32_t gone_len;
    char uname[109];            /* the bound name (abstract: starts with NUL) */
    uint32_t unamelen;
    struct lldomain *ll_domain; /* a unix socket's creator's Landlock domain (scopes, ABI 6) */
    int uname_copy;             /* uname: the listener's, shown by an accepted one (not its own) */
    struct socket *unext;       /* all AF_UNIX sockets */
    uint64_t serial;            /* AF_UNIX: never reused, to find it again after a sleep */
    /* AF_UNIX: the collector of descriptor cycles (unix.c unix_gc) */
    struct file *gc_file;       /* our file, as seen in flight */
    int gc_inflight;            /* how many of its references are in flight */
    int gc_state;
    struct socket *gc_next;     /* its work list */
    /* AF_PACKET and raw IP (packet.c) */
    int ifindex;                /* bound to this interface (0: any) */
    int hdrincl;                /* IP_HDRINCL: the program writes the IP header */
    int auxdata;                /* PACKET_AUXDATA: a control message with each frame */
    struct sock_filter_k *filter;   /* SO_ATTACH_FILTER: classic BPF */
    int filter_len;
    uint8_t filter_locked;      /* SO_LOCK_FILTER: the filter cannot be changed or taken off (nor the lock) */
    struct pring *pring;        /* PACKET_RX_RING: frames go into memory the program maps */
    int tp_reserve;             /* PACKET_RESERVE: bytes left free before each frame in it */
    int tp_ignore_out;          /* PACKET_IGNORE_OUTGOING */
    uint32_t tp_packets, tp_drops;      /* PACKET_STATISTICS, since last read */
    /* ICMP errors (ticket 0093): IP_RECVERR's queue, read by recvmsg(MSG_ERRQUEUE) */
    struct sockopts o;
    struct { uint32_t g; int index; } mc4[8];   /* IP_ADD_MEMBERSHIP's groups (g 0: free) */
    int mcif4;                  /* IP_MULTICAST_IF */
    uint32_t icmp_filter;       /* ICMP_FILTER: a set bit blocks that type (raw ICMP) */
    int bound_port;             /* bind was asked for its port (else a disconnect gives it back) */
    int bound4, bound6;         /* bind gave it an IPv4, an IPv6 address (a connect keeps it) */
    uint64_t rcvtimeo, sndtimeo;    /* SO_RCVTIMEO, SO_SNDTIMEO: ticks (0: for ever) */
    int recverr, recverr6;      /* (IPV6_RECVERR's: ICMPv6's errors) */
    struct errq *eq_head, *eq_tail;
    int eq_count;
};

/* an ICMP error kept for IP_RECVERR: Linux's sock_extended_err's fields, the offender (the error's sender),
   where the datagram it was about went, and that datagram's start (its payload: the quoted part) */
struct errq {
    struct errq *next;
    uint32_t ee_errno;
    uint8_t origin, type, code;
    uint32_t info;
    uint32_t offender, dst;     /* host order */
    uint16_t dport;
    uint16_t len;
    uint8_t is6;                /* an ICMPv6 one: offender6 and dst6 */
    uint8_t offender6[16], dst6[16];
    uint8_t data[];
};

/* sockets (socket.c) */
struct socket *sock_new(int type, int proto);
void sock_close(struct socket *s);
long sock_read(struct socket *s, char *buf, uint64_t n, int nonblock);
long sock_write(struct socket *s, const char *buf, uint64_t n, int nonblock);
int sock_poll(struct socket *s);
void sock_poll_wake(struct socket *s);     /* wake the pollers, if one looked at s */
void udp_deliver(struct socket *s, uint32_t src, uint16_t sport, const uint8_t *data, size_t len);
void dgram_deliver(struct socket *s, const struct dgram *meta, const uint8_t *data, size_t len);
int rq_full(const struct socket *s, size_t len);       /* no room for a datagram of len */
void nl_answer(struct socket *s, const uint8_t *data, size_t len);     /* a part of the answer to s's request */
struct socket *sock_first(void);    /* every AF_INET, AF_NETLINK and AF_PACKET socket */

/* AF_PACKET, raw IP and socket filters (packet.c) */
struct socket *packet_socket(int type, int proto, int *err);
long packet_bind(struct socket *s, unsigned long addr, uint64_t len);
long packet_setsockopt(struct socket *s, int opt, unsigned long val, uint64_t len);
long packet_getsockopt(struct socket *s, int opt, unsigned long val, unsigned long lenp);
int packet_ring_poll(struct socket *s);         /* a frame waits in the ring */
struct inode *packet_ring_pages(struct socket *s, uint64_t off, uint64_t len);  /* mmap's; 0: none, or not its size */
void packet_ring_free(struct socket *s);
long packet_getname(struct socket *s, unsigned long addr, unsigned long lenp);
uint32_t packet_name(const struct dgram *d, void *out, uint32_t room);
long packet_send(struct socket *s, const char *buf, uint64_t n, unsigned long addr, uint64_t alen);
struct netdev;
void packet_rx(struct netdev *d, const uint8_t *frame, size_t len, int outgoing);
void packet_lo(const uint8_t *pkt, size_t len, uint16_t type);
void packet_gone(void);                         /* a packet socket closed */
int raw_ip_rx(const uint8_t *pkt, size_t len, uint8_t proto, uint32_t src, uint32_t dst);    /* 1: a raw socket took it */
long raw_send(struct socket *s, uint32_t dst, const char *buf, uint64_t n);
long sock_attach_filter(struct socket *s, unsigned long val, uint64_t len);

/* TCP (tcp.c) */
int tcp_connect(struct socket *s, uint32_t ip, uint16_t port, int nonblock);
int tcp_connect6(struct socket *s, const uint8_t *a6, uint32_t scope, uint16_t port, int nonblock);
int tcp_endpoints6(struct tcb *t, uint8_t *lip6, uint8_t *rip6);
void tcp_icmp_err6(const uint8_t *lip6, uint16_t lport, const uint8_t *rip6, uint16_t rport, int err, int fatal,
                   uint32_t pmtu);
int tcp_listen(struct socket *s, int backlog);
struct tcb *tcp_accept(struct socket *s, int nonblock, int *err);
void tcp_attach(struct tcb *t, struct socket *s);
void tcp_abandon(struct tcb *t);       /* an accepted one no socket was made for */
long tcp_send(struct socket *s, const char *buf, uint64_t n, int nonblock);
long tcp_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek);
/* the same to the user's pieces, from byte at of them on: from the ring, no buffer between */
struct seg;
#define MSG_PEEK  0x02
#define MSG_TRUNC 0x20
long tcp_recv_user(struct socket *s, const struct seg *v, long cnt, uint64_t at, uint64_t n, int nonblock, int flags);    /* (those two) */
long tcp_send_user(struct socket *s, const struct seg *v, long cnt, uint64_t n, int nonblock);
int sock_tcp(const struct socket *s);
void tcp_close(struct socket *s);
void tcp_linger(struct socket *s);      /* close's wait (SO_LINGER) */
#define TCP_INFO_SIZE 240
void tcp_info(struct socket *s, void *out);
int tcp_shutdown(struct socket *s, int how);
int tcp_disconnect(struct socket *s);
int tcp_poll(struct socket *s);
int tcp_error(struct socket *s);    /* the pending error, cleared */
void tcp_endpoints(struct tcb *t, uint32_t *lip, uint16_t *lport, uint32_t *rip, uint16_t *rport);
int tcp_state_code(struct tcb *t);
void tcp_proc_queues(struct tcb *t, uint32_t *tx, uint32_t *rx);
uint32_t tcp_uid(struct tcb *t);
struct tcb *tcp_unowned(struct tcb *at, struct ns *net, int six);
uint16_t ephemeral_port(int type);

/* AF_UNIX (unix.c) */
struct socket *unix_new(int type);
void unix_close(struct socket *s);
long unix_bind(struct socket *s, uint64_t addr, uint64_t len);
long unix_listen(struct socket *s, int backlog);
struct unix_diag_info {
    uint8_t type, state;
    uint32_t rq, wq;
    uint64_t cookie;
};
int unix_diag_find(uint32_t ino, uint64_t cookie, struct unix_diag_info *out);
long unix_connect(struct socket *s, uint64_t addr, uint64_t len, int nonblock);
struct socket *unix_accept(struct socket *s, int nonblock, int *err);
long unix_socketpair(int type, struct socket **a, struct socket **b);
long unix_getname(struct socket *s, uint64_t addr, uint64_t lenp, int peer);
/* who sent what one read took: the call's own, not the socket's (two
   threads may read one socket, and each answers its own message) */
struct unix_cred { int pid; uint32_t uid, gid; };    /* a message's sender, as SCM_CREDENTIALS said it (pid global) */
struct unix_from {
    int known;                  /* (pid, uid, gid, at are set; a stream's: only with a mark) */
    int pid;
    uint32_t uid, gid;
    int64_t at_sec, at_ns;
    uint32_t namelen;           /* 0: the sender has no name */
    char name[108];
};
uint32_t unix_sender(const struct unix_from *fr, unsigned long uaddr, uint32_t room);   /* recvfrom/recvmsg: its name; 0: none */
long unix_send(struct socket *s, const char *buf, uint64_t n, int nonblock, uint64_t addr,
               uint64_t alen);
long unix_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek, struct unix_from *fr);
/* the same, with descriptors (sendmsg/recvmsg): send takes r (0: none) in
   every case; recv gives what came with the bytes read (*r, or 0) */
long unix_sendmsg(struct socket *s, const char *buf, uint64_t n, int nonblock, uint64_t addr,
                  uint64_t alen, struct urights *r, const struct unix_cred *cr);    /* (cr 0: the caller's own) */
long unix_recvmsg(struct socket *s, char *buf, uint64_t n, int nonblock, int peek, struct urights **r,
                  struct unix_from *fr);        /* (fr: 0 if not asked) */
void urights_free(struct urights *r);
long urights_charge(struct urights *r);  /* the per-user limit (-ETOOMANYREFS); collects cycles first */
int unix_poll(struct socket *s);
void unix_shutdown(struct socket *s, int how);

/* netlink (netlink.c) */
long nl_send(struct socket *s, const char *buf, uint64_t n);
long net_ioctl(uint64_t req, unsigned long arg);
#define SIOCADDRT     0x890B
#define SIOCDELRT     0x890C
#define SIOCSIFADDR   0x8916
#define SIOCDIFADDR   0x8936
long net_ioctl6(uint64_t req, unsigned long arg);      /* those two on an AF_INET6 socket: a struct in6_ifreq */
long sock_ioctl(struct socket *s, uint64_t req, unsigned long arg);   /* FIONREAD, TIOCOUTQ */
long tcp_queued(struct socket *s, int out);
long net_proc_dev(char *buf, size_t n);
long net_proc_route(char *buf, size_t n);
long net_proc_arp(char *buf, size_t n);
long net_proc_sockets(char *buf, size_t n, int proto);  /* /proc/net/tcp, udp */
long unix_proc(char *buf, size_t n);                    /* /proc/net/unix */

/* the socket syscalls */
long sys_socketpair(int domain, int type, int proto, unsigned long sv);
long sys_socket(int domain, int type, int proto);
long sys_bind(long fd, unsigned long addr, uint64_t len);
long sys_listen(long fd, int backlog);
long sys_accept4(long fd, uint64_t addr, uint64_t lenp, int flags);
long sys_connect(long fd, uint64_t addr, uint64_t len);
long sys_getname(long fd, uint64_t addr, uint64_t lenp, int peer);
long sys_sendto(long fd, unsigned long buf, uint64_t n, int flags, uint64_t addr, uint64_t alen);
void sock_sigpipe(void);                /* SIGPIPE for a send to a gone peer, unless MSG_NOSIGNAL */
long sys_recvfrom(long fd, unsigned long buf, uint64_t n, int flags, unsigned long addr, unsigned long lenp);
long sys_msg(long fd, unsigned long msg, int flags, int recv);
long sys_shutdown(long fd, int how);
long sys_getsockopt(long fd, int level, int opt, unsigned long val, unsigned long lenp);
long sys_setsockopt(long fd, int level, int opt, unsigned long val, uint64_t len);

/* netlink multicast: to every socket of that protocol listening to one
   of groups; port 0 and the kernel's credentials when the kernel sends */
#define NETLINK_ROUTE 0
#define NETLINK_USERSOCK 2          /* between programs only: the kernel takes nothing */
#define NETLINK_KOBJECT_UEVENT 15
#define NETLINK_GENERIC 16
#define NETLINK_NETFILTER 12
void nl_broadcast(int proto, uint32_t groups, const void *buf, size_t len, uint32_t port, int pid,
                  uint32_t uid, uint32_t gid);
#endif
