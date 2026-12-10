/* Rainyday network check: an HTTP GET to a host server, a ping-less UDP echo
   through loopback, and a TCP server the host connects to.
   usage: nettest get IP PORT PATH | serve PORT | loop | unix */
#define _GNU_SOURCE             /* struct ucred, in glibc */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include <poll.h>
#include <time.h>

static int dial(const char *ip, int port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { perror("socket"); exit(1); }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = inet_addr(ip);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("connect"); exit(1); }
    return s;
}

static int get(const char *ip, int port, const char *path)
{
    int s = dial(ip, port);
    char req[512];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, ip);
    write(s, req, n);
    long total = 0, body = 0;
    char buf[4096];
    unsigned sum = 0;
    int state = 0;                      /* matching the blank line after the headers */
    while ((n = read(s, buf, sizeof buf)) > 0) {
        for (int i = 0; i < n; i++) {
            char c = buf[i];
            if (state == 4) {
                sum = sum * 31 + (unsigned char)c;
                body++;
            } else if ((c == '\r' && (state == 0 || state == 2)) || (c == '\n' && (state == 1 || state == 3))) {
                state++;
            } else {
                state = c == '\r' ? 1 : 0;
            }
        }
        total += n;
    }
    close(s);
    printf("nettest: got %ld bytes, body %ld, hash %08x\n", total, body, sum);
    return 0;
}

static int serve(int port)
{
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (bind(l, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); return 1; }
    if (listen(l, 4) < 0) { perror("listen"); return 1; }
    printf("nettest: listening on %d\n", port);
    fflush(stdout);
    int c = accept(l, 0, 0);
    if (c < 0) { perror("accept"); return 1; }
    char buf[256];
    int n = read(c, buf, sizeof buf - 1);
    if (n < 0) n = 0;
    buf[n] = 0;
    char out[400];
    n = snprintf(out, sizeof out, "hello from rainyday, you said: %s", buf);
    write(c, out, n);
    close(c);
    close(l);
    printf("nettest: served one client\n");
    return 0;
}

static int loop(void)
{
    /* UDP to ourselves */
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(7777);
    a.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind(u, (struct sockaddr *)&a, sizeof a);
    int v = socket(AF_INET, SOCK_DGRAM, 0);
    sendto(v, "ping-udp", 8, 0, (struct sockaddr *)&a, sizeof a);
    char buf[64];
    int n = recv(u, buf, sizeof buf - 1, 0);
    buf[n > 0 ? n : 0] = 0;
    printf("nettest: udp loopback got '%s'\n", buf);
    /* TCP to ourselves: a forked server */
    int l = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = htons(7778);
    bind(l, (struct sockaddr *)&a, sizeof a);
    listen(l, 1);
    if (fork() == 0) {
        int c = accept(l, 0, 0);
        char b[64];
        int k = read(c, b, sizeof b);
        write(c, b, k);           /* echo */
        close(c);
        _exit(0);
    }
    int s = dial("127.0.0.1", 7778);
    write(s, "ping-tcp", 8);
    n = read(s, buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    printf("nettest: tcp loopback got '%s'\n", buf);
    close(s);
    return 0;
}

/* AF_UNIX: socketpair, a stream server on a path and on an abstract name,
   peer credentials, end of file, and EPIPE once the peer is gone */
static int unix_check(void)
{
    int sv[2], fails = 0;
    char buf[64];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) { perror("socketpair"); return 1; }
    write(sv[0], "pair", 4);
    int n = read(sv[1], buf, sizeof buf);
    if (n != 4 || memcmp(buf, "pair", 4)) { printf("unix: socketpair FAIL\n"); fails++; }
    close(sv[0]);
    if (read(sv[1], buf, sizeof buf) != 0) { printf("unix: no EOF FAIL\n"); fails++; }
    signal(SIGPIPE, SIG_IGN);
    if (write(sv[1], "x", 1) != -1 || errno != EPIPE) { printf("unix: no EPIPE FAIL\n"); fails++; }
    close(sv[1]);

    for (int abstract = 0; abstract < 2; abstract++) {
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        socklen_t alen;
        if (abstract) {
            memcpy(a.sun_path, "\0rainyday-test", 14);
            alen = sizeof a.sun_family + 14;
        } else {
            strcpy(a.sun_path, "/tmp/nettest.sock");
            unlink(a.sun_path);
            alen = sizeof a;
        }
        int l = socket(AF_UNIX, SOCK_STREAM, 0);
        if (bind(l, (struct sockaddr *)&a, alen) < 0 || listen(l, 4) < 0) {
            perror("unix bind/listen");
            return 1;
        }
        int pid = fork();
        if (pid == 0) {
            int c = accept(l, 0, 0);
            struct ucred cr;
            socklen_t cl = sizeof cr;
            getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl);
            int k = read(c, buf, sizeof buf);
            char out[96];
            int m = snprintf(out, sizeof out, "%.*s from pid %d", k, buf, (int)cr.pid);
            write(c, out, m);
            close(c);
            _exit(0);
        }
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(s, (struct sockaddr *)&a, alen) < 0) { perror("unix connect"); return 1; }
        write(s, "hi", 2);
        n = read(s, buf, sizeof buf - 1);
        buf[n > 0 ? n : 0] = 0;
        char want[64];
        snprintf(want, sizeof want, "hi from pid %d", (int)getpid());
        printf("unix: %s stream got '%s'%s\n", abstract ? "abstract" : "path", buf,
               strcmp(buf, want) ? " FAIL" : "");
        fails += strcmp(buf, want) != 0;
        close(s);
        close(l);
        waitpid(pid, 0, 0);
    }
    printf("unix: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

/* ICMP errors (ticket 0093): port unreachable to a connected UDP socket (ECONNREFUSED); the same on
   IP_RECVERR's queue; an ARP no one answers as host unreachable to a ping socket */
static int one_err(int s, int want_errno, int want_type, int want_code, const char *what)
{
    struct pollfd p = { s, 0, 0 };
    for (int i = 0; i < 50 && !(p.revents & POLLERR); i++)
        poll(&p, 1, 100);
    char data[64], ctl[128];
    struct sockaddr_in to;
    struct iovec v = { data, sizeof data };
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_name = &to, m.msg_namelen = sizeof to, m.msg_iov = &v, m.msg_iovlen = 1;
    m.msg_control = ctl, m.msg_controllen = sizeof ctl;
    ssize_t n = recvmsg(s, &m, MSG_ERRQUEUE | MSG_DONTWAIT);
    if (n < 0) {
        printf("icmperr: %s: no error queued (%s)\n", what, strerror(errno));
        return 1;
    }
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (!c || c->cmsg_level != IPPROTO_IP || c->cmsg_type != IP_RECVERR) {
        printf("icmperr: %s: no IP_RECVERR message\n", what);
        return 1;
    }
    unsigned char *e = CMSG_DATA(c);
    unsigned ee_errno;
    memcpy(&ee_errno, e, 4);
    struct sockaddr_in off;
    memcpy(&off, e + 16, sizeof off);
    char from[20];
    snprintf(from, sizeof from, "%s", inet_ntoa(off.sin_addr));
    printf("icmperr: %s: errno %u origin %u type %u code %u from %s, %zd bytes back, to %s\n", what, ee_errno, e[4],
           e[5], e[6], from, n, inet_ntoa(to.sin_addr));
    int bad = (int)ee_errno != want_errno || e[4] != 2 || e[5] != want_type || e[6] != want_code;
    int soe = 0;
    socklen_t sl = sizeof soe;
    getsockopt(s, SOL_SOCKET, SO_ERROR, &soe, &sl);
    if (soe != 0) {                     /* (read from the queue: cleared, as Linux) */
        printf("icmperr: %s: SO_ERROR %d\n", what, soe);
        bad = 1;
    }
    return bad;
}

static int icmperr(void)
{
    int bad = 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(9);              /* (discard: nobody there) */
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    connect(u, (struct sockaddr *)&a, sizeof a);
    send(u, "x", 1, 0);
    char b[16];
    struct pollfd p = { u, POLLIN, 0 };
    poll(&p, 1, 2000);
    ssize_t n = recv(u, b, sizeof b, MSG_DONTWAIT);
    printf("icmperr: connected UDP to a closed port: %zd %s\n", n, n < 0 ? strerror(errno) : "");
    if (n >= 0 || errno != ECONNREFUSED)
        bad = 1;
    close(u);
    u = socket(AF_INET, SOCK_DGRAM, 0);
    int on = 1;
    if (setsockopt(u, IPPROTO_IP, IP_RECVERR, &on, sizeof on) < 0) {
        perror("icmperr: IP_RECVERR");
        return 1;
    }
    sendto(u, "hello", 5, 0, (struct sockaddr *)&a, sizeof a);
    bad |= one_err(u, ECONNREFUSED, 3, 3, "IP_RECVERR, port unreachable");
    close(u);
    int pg = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (pg < 0) {
        perror("icmperr: ping socket");
        return 1;
    }
    setsockopt(pg, IPPROTO_IP, IP_RECVERR, &on, sizeof on);
    unsigned char echo[16] = { 8, 0 };
    a.sin_addr.s_addr = inet_addr("10.0.2.77");     /* (on QEMU's net, nobody: no ARP answer) */
    a.sin_port = 0;
    time_t t0 = time(0);
    if (sendto(pg, echo, sizeof echo, 0, (struct sockaddr *)&a, sizeof a) < 0)
        perror("icmperr: ping sendto");
    struct pollfd q = { pg, 0, 0 };
    poll(&q, 1, 8000);
    bad |= one_err(pg, EHOSTUNREACH, 3, 1, "ping, no ARP answer");
    printf("icmperr: after %ld s\n", (long)(time(0) - t0));
    close(pg);
    /* a protocol nobody takes (253, through IP_HDRINCL): protocol unreachable, seen by a raw ICMP socket */
    int ic = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP), rw = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
    if (ic < 0 || rw < 0) {
        perror("icmperr: raw sockets");
        bad = 1;
    } else {
        unsigned char pk[28] = { 0x45, 0, 0, 28, 0x12, 0x34, 0, 0, 64, 253, 0, 0, 127, 0, 0, 1, 127, 0, 0, 1 };
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sendto(rw, pk, sizeof pk, 0, (struct sockaddr *)&a, sizeof a);
        unsigned char r[128];
        int got = 0;
        for (int i = 0; i < 5 && !got; i++) {
            struct pollfd q2 = { ic, POLLIN, 0 };
            if (poll(&q2, 1, 400) <= 0)
                continue;
            ssize_t k = recv(ic, r, sizeof r, 0);
            if (k >= 20 + 8 + 20) {
                unsigned char *m = r + (r[0] & 15) * 4;
                got = m[0] == 3 && m[1] == 2 && m[8 + 9] == 253;
            }
        }
        printf("icmperr: protocol 253: %s\n", got ? "protocol unreachable" : "no answer");
        bad |= !got;
    }
    printf("icmperr: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

int main(int argc, char **argv)
{
    if (argc >= 5 && !strcmp(argv[1], "get"))
        return get(argv[2], atoi(argv[3]), argv[4]);
    if (argc >= 3 && !strcmp(argv[1], "serve"))
        return serve(atoi(argv[2]));
    if (argc >= 2 && !strcmp(argv[1], "loop"))
        return loop();
    if (argc >= 2 && !strcmp(argv[1], "unix"))
        return unix_check();
    if (argc >= 2 && !strcmp(argv[1], "icmperr"))
        return icmperr();
    fprintf(stderr, "usage: nettest get IP PORT PATH | serve PORT | loop\n");
    return 2;
}
