/* Rainyday: capabilities and prctl. Run as root. capget/capset (versions,
   the subset rules), capabilities doing their checks (DAC, chown, raw
   sockets, privileged ports), what setuid, seteuid and setfsuid do to
   them, KEEPCAPS, the bounding set and ambient capabilities across exec;
   prctl's name, pdeathsig, subreaper, no_new_privs, tid address.
   Prints "captest: ok".   captest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fsuid.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/capability.h>

static int bad;
static const char *self = "/proc/self/exe";

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("captest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

#define FULL ((1ULL << 41) - 1)
#define BIT(c) (1ULL << (c))

struct caps { uint64_t eff, perm, inh; };

static int get_caps(int pid, struct caps *c)
{
    struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, pid };
    struct __user_cap_data_struct d[2];
    if (syscall(SYS_capget, &h, d) != 0)
        return -1;
    c->eff = d[0].effective | (uint64_t)d[1].effective << 32;
    c->perm = d[0].permitted | (uint64_t)d[1].permitted << 32;
    c->inh = d[0].inheritable | (uint64_t)d[1].inheritable << 32;
    return 0;
}

static int set_caps(uint64_t eff, uint64_t perm, uint64_t inh)
{
    struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct d[2] = {
        { (uint32_t)eff, (uint32_t)perm, (uint32_t)inh },
        { (uint32_t)(eff >> 32), (uint32_t)(perm >> 32), (uint32_t)(inh >> 32) },
    };
    return (int)syscall(SYS_capset, &h, d);
}

static int bind_port(int port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    int r = bind(s, (struct sockaddr *)&a, sizeof a);
    int e = errno;
    close(s);
    errno = e;
    return r;
}

static uint64_t status_hex(const char *key)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    uint64_t v = ~0ULL;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, n) == 0)
            v = strtoull(line + n, 0, 16);
    if (f)
        fclose(f);
    return v;
}

/* run fn in a child; its exit status 0 means it passed */
static void in_child(const char *what, int (*fn)(void))
{
    pid_t pid = fork();
    if (pid == 0)
        _exit(fn());
    int st;
    check(what, waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static char secret[256];

static int dac(void)
{
    struct caps c;
    get_caps(0, &c);
    int ok = 1;
    /* without DAC_OVERRIDE but with DAC_READ_SEARCH: read, not write */
    ok &= set_caps(c.eff & ~BIT(CAP_DAC_OVERRIDE), c.perm, 0) == 0;
    int fd = open(secret, O_RDONLY);
    ok &= fd >= 0;
    close(fd);
    ok &= open(secret, O_WRONLY) == -1 && errno == EACCES;
    /* without either: nothing */
    ok &= set_caps(c.eff & ~BIT(CAP_DAC_OVERRIDE) & ~BIT(CAP_DAC_READ_SEARCH), c.perm, 0) == 0;
    ok &= open(secret, O_RDONLY) == -1 && errno == EACCES;
    /* still permitted: effective again */
    ok &= set_caps(c.eff, c.perm, 0) == 0;
    fd = open(secret, O_RDWR);
    ok &= fd >= 0;
    close(fd);
    return !ok;
}

static int drop_chown(void)
{
    struct caps c;
    get_caps(0, &c);
    int ok = set_caps(c.eff & ~BIT(CAP_CHOWN), c.perm & ~BIT(CAP_CHOWN), 0) == 0;
    ok &= chown(secret, 1000, 1000) == -1 && errno == EPERM;
    ok &= set_caps(c.eff, c.perm, 0) == -1 && errno == EPERM;    /* gone for good */
    ok &= set_caps(BIT(CAP_KILL), BIT(CAP_SETUID), 0) == -1 && errno == EPERM;  /* eff in perm */
    get_caps(0, &c);
    ok &= !(c.perm & BIT(CAP_CHOWN)) && (c.perm & BIT(CAP_KILL));
    return !ok;
}

static int setuid_drops(void)
{
    int ok = setuid(1000) == 0;
    struct caps c;
    get_caps(0, &c);
    ok &= c.eff == 0 && c.perm == 0;
    ok &= status_hex("CapEff:") == 0;
    ok &= bind_port(80) == -1 && errno == EACCES;
    return !ok;
}

static int keepcaps(void)
{
    int ok = prctl(PR_SET_KEEPCAPS, 1) == 0 && prctl(PR_GET_KEEPCAPS) == 1;
    ok &= setresuid(1000, 1000, 1000) == 0;
    struct caps c;
    get_caps(0, &c);
    ok &= c.eff == 0 && c.perm == FULL;
    ok &= set_caps(BIT(CAP_CHOWN), BIT(CAP_CHOWN), 0) == 0;
    ok &= chown(secret, 1000, 1000) == 0;
    return !ok;
}

static int seteuid_swaps(void)
{
    int ok = seteuid(1000) == 0;
    struct caps c;
    get_caps(0, &c);
    ok &= c.eff == 0 && c.perm == FULL;
    ok &= seteuid(0) == 0;
    get_caps(0, &c);
    ok &= c.eff == FULL;
    /* fsuid: the filesystem capabilities only */
    setfsuid(1000);
    get_caps(0, &c);
    ok &= !(c.eff & BIT(CAP_CHOWN)) && !(c.eff & BIT(CAP_DAC_OVERRIDE)) && (c.eff & BIT(CAP_KILL));
    setfsuid(0);
    get_caps(0, &c);
    ok &= c.eff == FULL;
    return !ok;
}

/* the bounding set, across exec as root */
static int bset(void)
{
    int ok = prctl(PR_CAPBSET_READ, CAP_NET_RAW) == 1;
    ok &= prctl(PR_CAPBSET_DROP, CAP_NET_RAW) == 0 && prctl(PR_CAPBSET_READ, CAP_NET_RAW) == 0;
    ok &= prctl(PR_CAPBSET_READ, 99) == -1 && errno == EINVAL;
    if (!ok)
        return 1;
    execl(self, "captest", "bset-child", (char *)0);
    return 2;
}

static int bset_child(void)
{
    struct caps c;
    get_caps(0, &c);
    int ok = c.perm == (FULL & ~BIT(CAP_NET_RAW)) && c.eff == c.perm;
    ok &= socket(AF_INET, SOCK_RAW, IPPROTO_ICMP) == -1 && errno == EPERM;
    return !ok;
}

/* ambient: a capability a plain user's program keeps across exec */
static int ambient(int raise)
{
    int ok = prctl(PR_SET_KEEPCAPS, 1) == 0 && setresuid(1000, 1000, 1000) == 0;
    uint64_t b = BIT(CAP_NET_BIND_SERVICE);
    ok &= set_caps(b, b, b) == 0;
    if (raise) {
        ok &= prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_NET_BIND_SERVICE, 0, 0) == 0;
        ok &= prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_NET_BIND_SERVICE, 0, 0) == 1;
        ok &= prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_CHOWN, 0, 0) == -1 && errno == EPERM;
    }
    if (!ok)
        return 1;
    execl(self, "captest", raise ? "amb-child" : "noamb-child", (char *)0);
    return 2;
}

static int ambient_on(void) { return ambient(1); }
static int ambient_off(void) { return ambient(0); }

static int amb_child(int has)
{
    struct caps c;
    get_caps(0, &c);
    uint64_t b = has ? BIT(CAP_NET_BIND_SERVICE) : 0;
    int ok = c.eff == b && c.perm == b && c.inh == BIT(CAP_NET_BIND_SERVICE);
    ok &= status_hex("CapAmb:") == b;
    ok &= has ? bind_port(80) == 0 : bind_port(80) == -1 && errno == EACCES;
    return !ok;
}

static int pdeath(void)
{
    int p[2];
    if (pipe(p) < 0)
        return 1;
    pid_t mid = fork();
    if (mid == 0) {
        pid_t g = fork();
        if (g == 0) {
            sigset_t s;
            sigemptyset(&s);
            sigaddset(&s, SIGUSR1);
            sigprocmask(SIG_BLOCK, &s, 0);
            prctl(PR_SET_PDEATHSIG, SIGUSR1);
            int sig = 0;
            if (prctl(PR_GET_PDEATHSIG, &sig) != 0 || sig != SIGUSR1)
                _exit(3);
            if (write(p[1], "r", 1) != 1)
                _exit(5);
            siginfo_t si;
            int got = sigwaitinfo(&s, &si);
            _exit(got == SIGUSR1 ? 0 : 4);
        }
        char c;
        if (read(p[0], &c, 1) != 1)
            _exit(6);
        _exit(0);                       /* and g's parent is gone */
    }
    waitpid(mid, 0, 0);
    /* the grandchild is ours now (we are a subreaper) */
    int st;
    pid_t w = wait(&st);
    return !(w > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "bset-child") == 0)
        return bset_child();
    if (argc > 1 && strcmp(argv[1], "amb-child") == 0)
        return amb_child(1);
    if (argc > 1 && strcmp(argv[1], "noamb-child") == 0)
        return amb_child(0);
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    snprintf(secret, sizeof secret, "%s/cap.%d", dir, getpid());

    /* root: everything */
    struct caps c;
    check("capget", get_caps(0, &c) == 0 && c.eff == FULL && c.perm == FULL && c.inh == 0);
    check("capget parent", get_caps(getppid(), &c) == 0);
    struct __user_cap_header_struct h = { 0, 0 };
    check("version query", syscall(SYS_capget, &h, 0) == 0 && h.version == _LINUX_CAPABILITY_VERSION_3);
    struct __user_cap_data_struct d[2];
    h.version = 0;
    check("bad version", syscall(SYS_capget, &h, d) == -1 && errno == EINVAL);
    h.version = _LINUX_CAPABILITY_VERSION_1;
    check("v1", syscall(SYS_capget, &h, d) == 0 && d[0].effective == 0xFFFFFFFF);
    h.version = _LINUX_CAPABILITY_VERSION_3;
    h.pid = 999999;
    check("no such pid", syscall(SYS_capget, &h, d) == -1 && errno == ESRCH);
    check("status", status_hex("CapEff:") == FULL && status_hex("CapBnd:") == FULL &&
                    status_hex("CapAmb:") == 0);
    FILE *f = fopen("/proc/sys/kernel/cap_last_cap", "r");
    int last = 0;
    check("cap_last_cap", f && fscanf(f, "%d", &last) == 1 && last >= 40);
    if (f)
        fclose(f);
    check("bind 80 as root", bind_port(80) == 0);

    int fd = open(secret, O_CREAT | O_WRONLY | O_TRUNC, 0);
    check("secret", fd >= 0);
    close(fd);
    in_child("DAC capabilities", dac);
    in_child("dropped CHOWN", drop_chown);
    in_child("setuid drops all", setuid_drops);
    in_child("KEEPCAPS", keepcaps);
    in_child("seteuid, setfsuid", seteuid_swaps);
    in_child("bounding set over exec", bset);
    in_child("ambient over exec", ambient_on);
    in_child("no ambient over exec", ambient_off);

    /* prctl */
    char name[16] = "";
    check("set name", prctl(PR_SET_NAME, "a-new-name-longer-than-15") == 0 &&
                      prctl(PR_GET_NAME, name) == 0 && strcmp(name, "a-new-name-long") == 0);
    f = fopen("/proc/self/comm", "r");
    char comm[32] = "";
    check("comm", f && fgets(comm, sizeof comm, f) && strncmp(comm, "a-new-name-long", 15) == 0);
    if (f)
        fclose(f);
    check("dumpable", prctl(PR_GET_DUMPABLE) == 1);
    check("no_new_privs", prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 0);
    check("subreaper", prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
    int sr = 0;
    check("subreaper get", prctl(PR_GET_CHILD_SUBREAPER, &sr) == 0 && sr == 1);
    check("pdeathsig and subreaper", pdeath() == 0);
    int *tidp = 0;
    check("tid address", prctl(PR_GET_TID_ADDRESS, &tidp) == 0 && tidp != 0);
    check("bad option", prctl(12345) == -1 && errno == EINVAL);
    pid_t pid = fork();
    if (pid == 0) {
        int ok = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1;
        _exit(!ok);
    }
    int st;
    check("set no_new_privs", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    unlink(secret);
    if (!bad)
        printf("captest: ok\n");
    return bad;
}
