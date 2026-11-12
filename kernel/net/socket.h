/* Gibux: BSD sockets over the IPv4 stack. */
#ifndef GIBUX_SOCKET_H
#define GIBUX_SOCKET_H

#include <stdint.h>
#include <stddef.h>

#define AF_UNIX  1
#define AF_INET  2

#define SOCK_STREAM   1
#define SOCK_DGRAM    2
#define SOCK_RAW      3
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC  02000000

struct sockaddr_in_k {
    uint16_t family;
    uint16_t port;              /* network order */
    uint32_t addr;              /* network order */
    uint8_t zero[8];
};

struct dgram {
    struct dgram *next;
    uint32_t src;               /* host order */
    uint16_t sport;
    uint16_t len;
    uint8_t data[];
};

struct tcb;

struct socket {
    int type, proto;
    uint32_t lip, rip;          /* host order; lip 0: any */
    uint16_t lport, rport;      /* host order */
    int connected;
    int err;                    /* pending error (positive errno), for SO_ERROR */
    int shut_rd, shut_wr;
    /* datagrams (UDP, ICMP) */
    struct dgram *rq_head, *rq_tail;
    int rq_count;
    /* stream */
    struct tcb *tcb;            /* the connection */
    int listening, backlog, nq;
    struct tcb *acceptq;        /* established, not yet accepted */
    struct socket *next;        /* all sockets */
};

/* sockets (socket.c) */
struct socket *sock_new(int type, int proto);
void sock_close(struct socket *s);
long sock_read(struct socket *s, char *buf, uint64_t n, int nonblock);
long sock_write(struct socket *s, const char *buf, uint64_t n, int nonblock);
int sock_poll(struct socket *s);
void udp_deliver(struct socket *s, uint32_t src, uint16_t sport, const uint8_t *data, size_t len);

/* TCP (tcp.c) */
int tcp_connect(struct socket *s, uint32_t ip, uint16_t port, int nonblock);
int tcp_listen(struct socket *s, int backlog);
struct tcb *tcp_accept(struct socket *s, int nonblock, int *err);
void tcp_attach(struct tcb *t, struct socket *s);
long tcp_send(struct socket *s, const char *buf, uint64_t n, int nonblock);
long tcp_recv(struct socket *s, char *buf, uint64_t n, int nonblock, int peek);
void tcp_close(struct socket *s);
void tcp_shutdown(struct socket *s, int how);
int tcp_poll(struct socket *s);
int tcp_error(struct socket *s);    /* the pending error, cleared */
void tcp_endpoints(struct tcb *t, uint32_t *lip, uint16_t *lport, uint32_t *rip, uint16_t *rport);
uint16_t ephemeral_port(int type);

/* the socket syscalls */
long sys_socket(int domain, int type, int proto);
long sys_bind(long fd, uint64_t addr, uint64_t len);
long sys_listen(long fd, int backlog);
long sys_accept4(long fd, uint64_t addr, uint64_t lenp, int flags);
long sys_connect(long fd, uint64_t addr, uint64_t len);
long sys_getname(long fd, uint64_t addr, uint64_t lenp, int peer);
long sys_sendto(long fd, uint64_t buf, uint64_t n, int flags, uint64_t addr, uint64_t alen);
long sys_recvfrom(long fd, uint64_t buf, uint64_t n, int flags, uint64_t addr, uint64_t lenp);
long sys_msg(long fd, uint64_t msg, int flags, int recv);
long sys_shutdown(long fd, int how);
long sys_getsockopt(long fd, int level, int opt, uint64_t val, uint64_t lenp);

#endif
