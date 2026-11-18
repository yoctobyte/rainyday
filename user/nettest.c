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
    fprintf(stderr, "usage: nettest get IP PORT PATH | serve PORT | loop\n");
    return 2;
}
