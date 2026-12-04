/* Rainyday: seccomp user notification (ticket 0069), as a container's
   supervisor uses it. A child installs a filter sending mkdir to a
   listener (NEW_LISTENER), hands the listener to its parent over a unix
   socket (SCM_RIGHTS) and makes directories; the parent answers each:
   an errno, CONTINUE (the mkdir really happens), a value, a descriptor of
   its own put into the child (ADDFD with SEND), no answer while a signal
   interrupts the call (EINTR; the id no longer valid), and its listener
   closed under a waiting call (ENOSYS). Poll says POLLIN with a call
   waiting and POLLHUP once the child is gone. A second listener on the
   same path is EBUSY. Runs on Linux the same. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/filter.h>
#include <linux/seccomp.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("seccompnotif: FAILED: " __VA_ARGS__); printf("\n"); fflush(stdout); fails++; } } while (0)

static int seccomp(unsigned op, unsigned flags, void *a) { return (int)syscall(SYS_seccomp, op, flags, a); }

static int install(unsigned flags)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_mkdir, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_USER_NOTIF),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog p = { sizeof f / sizeof f[0], f };
    return seccomp(SECCOMP_SET_MODE_FILTER, flags, &p);
}

static void send_fd(int s, int fd)
{
    char c = 'f';
    struct iovec iov = { &c, 1 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof fd);
    sendmsg(s, &m, 0);
}

static int recv_fd(int s)
{
    char c;
    struct iovec iov = { &c, 1 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
    if (recvmsg(s, &m, 0) != 1)
        return -1;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    int fd = -1;
    if (h && h->cmsg_type == SCM_RIGHTS)
        memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

static void on_alarm(int s) { (void)s; }

static void say(int s, const char *line)
{
    if (write(s, line, strlen(line)) < 0)
        _exit(2);
}

/* the child: each result one line on the socket */
static void child(int s)
{
    char line[64];
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    int lfd = install(SECCOMP_FILTER_FLAG_NEW_LISTENER);
    if (lfd < 0) {
        dprintf(s, "listener %d\n", errno);
        _exit(1);
    }
    int again = install(SECCOMP_FILTER_FLAG_NEW_LISTENER);
    int again_errno = errno;
    send_fd(s, lfd);
    close(lfd);
    long r;
    r = syscall(SYS_mkdir, "/tmp/sn-errno", 0755);   /* (the system call itself: a C library may take mkdirat) */
    snprintf(line, sizeof line, "errno %ld %d\n", r, r < 0 ? errno : 0);
    say(s, line);
    r = syscall(SYS_mkdir, "/tmp/sn-continue", 0755);   /* (the system call itself: a C library may take mkdirat) */
    snprintf(line, sizeof line, "continue %ld\n", r);
    say(s, line);
    r = syscall(SYS_mkdir, "/tmp/sn-value", 0755);
    snprintf(line, sizeof line, "value %ld\n", r);
    say(s, line);
    r = syscall(SYS_mkdir, "/tmp/sn-addfd", 0755);   /* (the answer: a descriptor) */
    if (r >= 0)
        say((int)r, "through-addfd");
    snprintf(line, sizeof line, "addfd %ld\n", r);
    say(s, line);
    struct sigaction sa = { 0 };
    sa.sa_handler = on_alarm;            /* (no SA_RESTART: EINTR comes back) */
    sigaction(SIGALRM, &sa, 0);
    alarm(1);
    r = syscall(SYS_mkdir, "/tmp/sn-signal", 0755);   /* (the system call itself: a C library may take mkdirat) */
    snprintf(line, sizeof line, "signal %ld %d\n", r, r < 0 ? errno : 0);
    say(s, line);
    r = syscall(SYS_mkdir, "/tmp/sn-closed", 0755);   /* (the system call itself: a C library may take mkdirat) */
    snprintf(line, sizeof line, "closed %ld %d busy %d %d\n", r, r < 0 ? errno : 0, again, again_errno);
    say(s, line);
    _exit(0);
}

static int recv_notif(int lfd, struct seccomp_notif *n)
{
    memset(n, 0, sizeof *n);
    return ioctl(lfd, SECCOMP_IOCTL_NOTIF_RECV, n);
}

static int reply(int lfd, __u64 id, long val, int error, unsigned flags)
{
    struct seccomp_notif_resp r = { .id = id, .val = val, .error = error, .flags = flags };
    return ioctl(lfd, SECCOMP_IOCTL_NOTIF_SEND, &r);
}

static void expect_line(FILE *in, const char *want)
{
    char got[96] = "";
    if (!fgets(got, sizeof got, in))
        strcpy(got, "(nothing)\n");
    got[strcspn(got, "\n")] = 0;
    CHECK(strcmp(got, want) == 0, "child said '%s', not '%s'", got, want);
}

int main(void)
{
    unsigned a = SECCOMP_RET_USER_NOTIF;
    CHECK(seccomp(SECCOMP_GET_ACTION_AVAIL, 0, &a) == 0, "USER_NOTIF not available: %s", strerror(errno));
    rmdir("/tmp/sn-continue");
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        child(sv[1]);
    }
    close(sv[1]);
    int lfd = recv_fd(sv[0]);
    CHECK(lfd >= 0, "no listener from the child");
    if (lfd < 0)
        return 1;
    FILE *in = fdopen(dup(sv[0]), "r");
    struct seccomp_notif n;
    struct pollfd p = { lfd, POLLIN, 0 };
    CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN), "poll: no POLLIN (%#x)", p.revents);

    /* an errno */
    CHECK(recv_notif(lfd, &n) == 0, "RECV: %s", strerror(errno));
    CHECK(n.data.nr == SYS_mkdir && n.pid == (__u32)pid, "the call: nr %d pid %u (child %d)", n.data.nr, n.pid, pid);
    CHECK(ioctl(lfd, SECCOMP_IOCTL_NOTIF_ID_VALID, &n.id) == 0, "ID_VALID: %s", strerror(errno));
    CHECK(reply(lfd, n.id, 0, -EACCES, 0) == 0, "SEND: %s", strerror(errno));
    CHECK(reply(lfd, n.id, 0, -EACCES, 0) < 0 && (errno == ENOENT || errno == EINPROGRESS),
          "a second SEND: not refused (%s)", strerror(errno));   /* (Linux: EINPROGRESS until the child has woken) */
    expect_line(in, "errno -1 13");

    /* CONTINUE: the call runs */
    CHECK(recv_notif(lfd, &n) == 0, "RECV 2: %s", strerror(errno));
    CHECK(reply(lfd, n.id, 1, 0, SECCOMP_USER_NOTIF_FLAG_CONTINUE) < 0 && errno == EINVAL, "CONTINUE with a value: not EINVAL");
    CHECK(reply(lfd, n.id, 0, 0, SECCOMP_USER_NOTIF_FLAG_CONTINUE) == 0, "SEND CONTINUE: %s", strerror(errno));
    expect_line(in, "continue 0");
    struct stat st;
    CHECK(stat("/tmp/sn-continue", &st) == 0 && S_ISDIR(st.st_mode), "CONTINUE: no directory made");

    /* a value */
    CHECK(recv_notif(lfd, &n) == 0, "RECV 3: %s", strerror(errno));
    CHECK(reply(lfd, n.id, 42, 0, 0) == 0, "SEND 42: %s", strerror(errno));
    expect_line(in, "value 42");

    /* ADDFD with SEND: the child writes into our pipe */
    int pp[2];
    CHECK(pipe(pp) == 0, "pipe");
    CHECK(recv_notif(lfd, &n) == 0, "RECV 4: %s", strerror(errno));
    struct seccomp_notif_addfd ad = { .id = n.id, .flags = SECCOMP_ADDFD_FLAG_SEND, .srcfd = (__u32)pp[1] };
    int got = ioctl(lfd, SECCOMP_IOCTL_NOTIF_ADDFD, &ad);
    CHECK(got >= 0, "ADDFD: %s", strerror(errno));
    close(pp[1]);
    char line[64];
    snprintf(line, sizeof line, "addfd %d", got);
    expect_line(in, line);
    char buf[32] = "";
    CHECK(read(pp[0], buf, sizeof buf - 1) > 0, "read the pipe");
    CHECK(strcmp(buf, "through-addfd") == 0, "ADDFD: the pipe got '%s'", buf);

    /* a signal while we hold the call: EINTR, the id gone */
    CHECK(recv_notif(lfd, &n) == 0, "RECV 5: %s", strerror(errno));
    expect_line(in, "signal -1 4");
    CHECK(ioctl(lfd, SECCOMP_IOCTL_NOTIF_ID_VALID, &n.id) < 0 && errno == ENOENT, "after EINTR: the id still valid");
    CHECK(reply(lfd, n.id, 0, 0, 0) < 0 && errno == ENOENT, "after EINTR: SEND not ENOENT");

    /* the listener closed under a waiting call: ENOSYS */
    CHECK(recv_notif(lfd, &n) == 0, "RECV 6: %s", strerror(errno));
    int keep = dup(lfd);
    close(lfd);
    p.fd = keep;
    p.events = POLLIN;
    CHECK(poll(&p, 1, 0) >= 0, "poll");
    close(keep);                         /* (the last: the listener goes) */
    expect_line(in, "closed -1 38 busy -1 16");
    int ws;
    waitpid(pid, &ws, 0);
    CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0, "the child: status %#x", ws);
    rmdir("/tmp/sn-continue");

    /* POLLHUP: a listener whose filter nobody runs under */
    int hs[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, hs);
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        int l = install(SECCOMP_FILTER_FLAG_NEW_LISTENER);
        send_fd(hs[1], l);
        _exit(0);
    }
    int hl = recv_fd(hs[0]);
    waitpid(pid, &ws, 0);
    p.fd = hl;
    p.events = POLLIN;
    p.revents = 0;
    CHECK(hl >= 0 && poll(&p, 1, 2000) == 1 && (p.revents & POLLHUP), "no POLLHUP once the child is gone (%#x)",
          p.revents);
    if (!fails)
        printf("seccompnotif: ok\n");
    return fails != 0;
}
