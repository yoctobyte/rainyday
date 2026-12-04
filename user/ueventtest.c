/* Rainyday: NETLINK_KOBJECT_UEVENT from a process, as udevd uses it: to a
   group (its monitors: group 2), and unicast to one socket by its port
   (the manager hands a worker its event so; the worker trusts it by the
   sender's port). An unbound port: ECONNREFUSED. Without CAP_NET_ADMIN:
   EPERM. As root; runs on Linux the same. Prints "ueventtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("ueventtest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad = 1; } } while (0)

static int sock(unsigned groups, unsigned *port)
{
    int s = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = groups };
    socklen_t al = sizeof a;
    if (s < 0 || bind(s, (void *)&a, sizeof a) < 0 || getsockname(s, (void *)&a, &al) < 0)
        return -1;
    *port = a.nl_pid;
    return s;
}

static long to(int s, unsigned port, unsigned groups, const char *m)
{
    struct sockaddr_nl d = { .nl_family = AF_NETLINK, .nl_pid = port, .nl_groups = groups };
    return sendto(s, m, strlen(m) + 1, 0, (void *)&d, sizeof d);
}

/* what came to s: its text, the sender's port and groups; -1: nothing */
static long got(int s, char *b, size_t n, unsigned *port, unsigned *groups)
{
    struct sockaddr_nl f = { 0 };
    socklen_t fl = sizeof f;
    usleep(20000);
    long r = recvfrom(s, b, n, 0, (void *)&f, &fl);
    *port = f.nl_pid;
    *groups = f.nl_groups;
    return r;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    unsigned pw, pm, pg, sp, sg;
    int worker = sock(0, &pw), manager = sock(0, &pm), mon = sock(2, &pg);
    char b[256];
    if (worker < 0 || manager < 0 || mon < 0) {
        printf("ueventtest: FAIL no sockets (errno %d)\n", errno);
        return 1;
    }
    CHECK(to(manager, pw, 0, "add@/devices/x") > 0, "unicast to the worker's port");
    CHECK(got(worker, b, sizeof b, &sp, &sg) > 0 && !strcmp(b, "add@/devices/x") && sp == pm && sg == 0,
          "the worker got it from the manager's port (port %u, want %u, groups %u)", sp, pm, sg);
    CHECK(got(mon, b, sizeof b, &sp, &sg) < 0 && errno == EAGAIN, "a unicast reached a monitor");
    CHECK(to(manager, pw + 0x7fff1, 0, "add@/devices/y") < 0 && errno == ECONNREFUSED, "nobody at the port: ECONNREFUSED");
    CHECK(to(manager, 0, 2, "change@/devices/z") > 0, "to group 2");
    CHECK(got(mon, b, sizeof b, &sp, &sg) > 0 && !strcmp(b, "change@/devices/z") && sg == 2, "the monitor got group 2's");
    CHECK(got(worker, b, sizeof b, &sp, &sg) < 0 && errno == EAGAIN, "a group's reached a socket in no group");
    /* a port id is one socket's: a second uevent socket cannot take the
       worker's (it would get the worker's events); another protocol may */
    int thief = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl ta = { .nl_family = AF_NETLINK, .nl_pid = pw };
    CHECK(thief >= 0 && bind(thief, (void *)&ta, sizeof ta) == -1 && errno == EADDRINUSE,
          "a second socket bound to the worker's port");
    CHECK(to(manager, pw, 0, "add@/devices/w") > 0 && got(worker, b, sizeof b, &sp, &sg) > 0 &&
          !strcmp(b, "add@/devices/w"), "the worker's event went elsewhere");
    close(thief);
    int route = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    CHECK(route >= 0 && bind(route, (void *)&ta, sizeof ta) == 0, "another protocol's socket on the same id");
    close(route);
    pid_t c = fork();
    if (c == 0) {
        if (setuid(1000) < 0)
            _exit(2);
        _exit(to(manager, pw, 0, "add@/devices/forged") < 0 && errno == EPERM ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a unicast without CAP_NET_ADMIN: EPERM");
    CHECK(got(worker, b, sizeof b, &sp, &sg) < 0, "the forged one arrived");
    if (!bad)
        printf("ueventtest: ok\n");
    return bad;
}
