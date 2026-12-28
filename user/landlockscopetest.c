/* landlockscopetest (ticket 0209): Landlock ABI 5 and 6.
   - IOCTL_DEV: a device opened in the domain takes no ioctl of its own
     (EACCES), FIOCLEX still; one opened before, or under a rule that
     grants it, does;
   - the abstract unix socket scope: connect and sendto to an abstract name
     made outside the domain are EPERM; one made inside works; a path
     name is not scoped;
   - the signal scope: kill outside the domain is EPERM, to itself and to
     its own child fine.
   Runs on Linux the same (6.12 or later: ABI 6). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#define SYS_landlock_add_rule 445
#define SYS_landlock_restrict_self 446
#endif
#define IOCTL_DEV (1ull << 15)
#define READ_FILE (1ull << 2)
#define SCOPE_UNIX 1ull
#define SCOPE_SIGNAL 2ull

struct attr { unsigned long long fs, net, scoped; };
struct path_beneath { unsigned long long allowed; int fd; } __attribute__((packed));

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("landlockscopetest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad++; } } while (0)

static int sandbox(unsigned long long fs, unsigned long long scoped, const char *grant)
{
    struct attr a = { fs, 0, scoped };
    int rs = (int)syscall(SYS_landlock_create_ruleset, &a, sizeof a, 0);
    if (rs < 0)
        return -1;
    if (grant) {
        struct path_beneath pb = { IOCTL_DEV, open(grant, O_PATH) };
        if (pb.fd < 0 || syscall(SYS_landlock_add_rule, rs, 1, &pb, 0))
            return -1;
        close(pb.fd);
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(SYS_landlock_restrict_self, rs, 0))
        return -1;
    close(rs);
    return 0;
}

static int child(void (*f)(void))
{
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        bad = 0;
        f();
        _exit(bad ? 1 : 0);
    }
    int st;
    return c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void t_ioctl(void)
{
    int before = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    CHECK(before >= 0, "open /dev/ptmx");
    CHECK(sandbox(IOCTL_DEV, 0, 0) == 0, "restrict (ioctl_dev)");
    int f = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    CHECK(f >= 0, "open /dev/ptmx in the domain");
    unsigned n;
    errno = 0;
    CHECK(ioctl(f, TIOCGPTN, &n) == -1 && errno == EACCES, "TIOCGPTN in the domain: EACCES");
    CHECK(ioctl(f, FIOCLEX) == 0, "FIOCLEX still");
    CHECK(ioctl(before, TIOCGPTN, &n) == 0, "TIOCGPTN on one opened before");
}

static void t_ioctl_granted(void)
{
    CHECK(sandbox(IOCTL_DEV, 0, "/dev/ptmx") == 0, "restrict (ioctl_dev, /dev/ptmx granted)");
    int f = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    unsigned n;
    CHECK(f >= 0 && ioctl(f, TIOCGPTN, &n) == 0, "TIOCGPTN where granted");
}

static socklen_t abstract(struct sockaddr_un *a, const char *name)
{
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    strcpy(a->sun_path + 1, name);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + strlen(name));
}

static void t_unix(void)
{
    struct sockaddr_un a;
    CHECK(sandbox(0, SCOPE_UNIX, 0) == 0, "restrict (abstract unix scope)");
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    socklen_t n = abstract(&a, "llscope-out");
    errno = 0;
    CHECK(connect(s, (struct sockaddr *)&a, n) == -1 && errno == EPERM, "connect outside: EPERM");
    int d = socket(AF_UNIX, SOCK_DGRAM, 0);
    n = abstract(&a, "llscope-dg");
    errno = 0;
    CHECK(sendto(d, "x", 1, 0, (struct sockaddr *)&a, n) == -1 && errno == EPERM, "sendto outside: EPERM");
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    n = abstract(&a, "llscope-in");
    CHECK(bind(l, (struct sockaddr *)&a, n) == 0 && listen(l, 1) == 0, "bind inside");
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(c, (struct sockaddr *)&a, n) == 0, "connect inside");
    struct sockaddr_un p = { .sun_family = AF_UNIX };
    strcpy(p.sun_path, "/tmp/llscope-path");
    int q = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(q, (struct sockaddr *)&p, sizeof p) == 0, "a path name: not scoped");
}

static pid_t outside;

static void t_signal(void)
{
    CHECK(sandbox(0, SCOPE_SIGNAL, 0) == 0, "restrict (signal scope)");
    errno = 0;
    CHECK(kill(outside, 0) == -1 && errno == EPERM, "kill outside: EPERM");
    errno = 0;
    CHECK(kill(getppid(), SIGCONT) == -1 && errno == EPERM, "kill the parent: EPERM");
    CHECK(kill(getpid(), 0) == 0, "kill itself");
    pid_t c = fork();
    if (c == 0) {
        pause();
        _exit(0);
    }
    int st;
    CHECK(c > 0 && kill(c, SIGTERM) == 0 && waitpid(c, &st, 0) == c && WIFSIGNALED(st), "kill its child");
    c = fork();
    if (c == 0)
        _exit(0);
    siginfo_t si;
    CHECK(waitid(P_PID, (id_t)c, &si, WEXITED | WNOWAIT) == 0 && kill(c, SIGKILL) == 0, "kill its child, a zombie");
    waitpid(c, &st, 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int abi = (int)syscall(SYS_landlock_create_ruleset, 0, 0, 1);
    if (abi < 6) {
        printf("landlockscopetest: ABI %d, 6 needed: skipped\nlandlockscopetest: ok\n", abi);
        return 0;
    }
    struct attr none = { 0, 0, 4 };
    errno = 0;
    CHECK(syscall(SYS_landlock_create_ruleset, &none, sizeof none, 0) == -1 && errno == EINVAL, "an unknown scope: EINVAL");
    struct attr only = { 0, 0, SCOPE_SIGNAL };
    int rs = (int)syscall(SYS_landlock_create_ruleset, &only, sizeof only, 0);
    CHECK(rs >= 0, "a ruleset of scopes only");
    close(rs);

    CHECK(child(t_ioctl), "ioctl_dev");
    CHECK(child(t_ioctl_granted), "ioctl_dev granted");

    struct sockaddr_un a;
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    socklen_t n = abstract(&a, "llscope-out");
    CHECK(bind(l, (struct sockaddr *)&a, n) == 0 && listen(l, 4) == 0, "bind outside");
    int d = socket(AF_UNIX, SOCK_DGRAM, 0);
    n = abstract(&a, "llscope-dg");
    CHECK(bind(d, (struct sockaddr *)&a, n) == 0, "bind a datagram one outside");
    struct sockaddr_un p = { .sun_family = AF_UNIX };
    strcpy(p.sun_path, "/tmp/llscope-path");
    unlink(p.sun_path);
    int pl = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(pl, (struct sockaddr *)&p, sizeof p) == 0 && listen(pl, 4) == 0, "bind a path one");
    CHECK(child(t_unix), "abstract unix scope");
    unlink(p.sun_path);

    outside = fork();
    if (outside == 0) {
        pause();
        _exit(0);
    }
    CHECK(child(t_signal), "signal scope");
    kill(outside, SIGKILL);
    waitpid(outside, 0, 0);

    printf(bad ? "landlockscopetest: FAILED\n" : "landlockscopetest: ok\n");
    return bad != 0;
}
