/* sysctls Alpine's stock /etc/sysctl.conf sets (ticket 0190): each is
   there, and takes what the kernel does and refuses the rest with
   EOPNOTSUPP ("what is taken is enforced"). ping_group_range is checked
   for real: a group outside it gets EACCES for a ping socket. Run as root;
   prints "sysctltest: ok" last, or the checks that failed. */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/uinput.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;

static void fail(const char *what)
{
    printf("sysctltest: FAIL %s (%s)\n", what, strerror(errno));
    fails++;
}

/* write v to /proc/sys/NAME: 0, or the errno */
static int put(const char *name, const char *v)
{
    char path[160];
    snprintf(path, sizeof path, "/proc/sys/%s", name);
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return errno;
    int e = write(fd, v, strlen(v)) == (ssize_t)strlen(v) ? 0 : errno;
    close(fd);
    return e;
}

static int get(const char *name, char *out, int n)
{
    char path[160];
    snprintf(path, sizeof path, "/proc/sys/%s", name);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, out, (size_t)n - 1);
    close(fd);
    if (k < 0)
        return -1;
    out[k] = 0;
    return 0;
}

/* NAME takes V (and reads it back), or refuses it with EOPNOTSUPP */
static void check(const char *name, const char *v, int taken)
{
    char what[200], back[64];
    int e = put(name, v);
    snprintf(what, sizeof what, "%s = %s: %s", name, v, taken ? "taken" : "EOPNOTSUPP");
    if (taken ? e != 0 : e != EOPNOTSUPP) {
        errno = e;
        fail(what);
        return;
    }
    if (get(name, back, sizeof back) < 0) {
        fail(what);
        return;
    }
    if (taken && strncmp(back, v, strlen(v)) != 0) {
        errno = 0;
        snprintf(what, sizeof what, "%s read back %s, not %s", name, back, v);
        fail(what);
    }
}

/* a child in group gid: may it open a ping socket? 1, 0 (EACCES), -1 (else) */
static int ping_as(gid_t gid)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, 0) || setgid(gid) || setuid(1000))
            _exit(3);
        int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
        _exit(s >= 0 ? 0 : errno == EACCES ? 1 : 2);
    }
    int st;
    if (p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st) == 0 ? 1 : WEXITSTATUS(st) == 1 ? 0 : -1;
}

/* kernel.hotplug: this program named as the helper; a uinput device
   made (an input "add" uevent); the helper's line looked for */
#define HPLOG "/tmp/sysctltest.hotplug"
static void hotplug_check(void)
{
    char self[256], back[300];
    ssize_t k = readlink("/proc/self/exe", self, sizeof self - 1);
    if (k <= 0) {
        fail("readlink /proc/self/exe");
        return;
    }
    self[k] = 0;
    unlink(HPLOG);
    if (put("kernel/hotplug", "relative/path") != EINVAL)
        fail("kernel.hotplug: a relative path EINVAL");
    char line[300];
    snprintf(line, sizeof line, "%s\n", self);
    if (put("kernel/hotplug", line) != 0 || get("kernel/hotplug", back, sizeof back) < 0 || strcmp(back, line)) {
        fail("kernel.hotplug set and read back");
        return;
    }
    int u = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    struct uinput_setup us;
    memset(&us, 0, sizeof us);
    strcpy(us.name, "sysctltest");
    us.id.bustype = BUS_VIRTUAL;
    if (u < 0 || ioctl(u, UI_SET_EVBIT, EV_KEY) || ioctl(u, UI_SET_KEYBIT, KEY_A) || ioctl(u, UI_DEV_SETUP, &us) ||
        ioctl(u, UI_DEV_CREATE)) {
        fail("a uinput device made");
        if (u >= 0)
            close(u);
        put("kernel/hotplug", "\n");
        return;
    }
    char got[512] = "";
    for (int i = 0; i < 50 && !strstr(got, "ACTION=add"); i++) {
        usleep(100000);
        int fd = open(HPLOG, O_RDONLY);
        if (fd >= 0) {
            ssize_t n = read(fd, got, sizeof got - 1);
            got[n > 0 ? n : 0] = 0;
            close(fd);
        }
    }
    ioctl(u, UI_DEV_DESTROY);
    close(u);
    if (put("kernel/hotplug", "\n") != 0 || get("kernel/hotplug", back, sizeof back) < 0 || strcmp(back, "\n"))
        fail("kernel.hotplug emptied");
    errno = 0;
    if (!strstr(got, "ACTION=add") || !strstr(got, "uid=0"))
        fail("the hotplug helper ran for the uevent, as root");
    else
        printf("sysctltest: hotplug helper: %s", got);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (getenv("ACTION") && getenv("DEVPATH")) {        /* run as kernel.hotplug's helper */
        int fd = open(HPLOG, O_WRONLY | O_CREAT | O_APPEND, 0600);
        char b[400];
        int n = snprintf(b, sizeof b, "ACTION=%s SUBSYSTEM=%s argv1=%s uid=%d ppid=%d\n", getenv("ACTION"),
                         getenv("SUBSYSTEM") ? getenv("SUBSYSTEM") : "-", argc > 1 ? argv[1] : "-", (int)getuid(), (int)getppid());
        if (fd >= 0 && write(fd, b, (size_t)n) < 0)
            return 1;
        return 0;
    }
    /* as Alpine 3.25's /etc/sysctl.conf */
    check("net/ipv4/tcp_syncookies", "1", 1);
    check("net/ipv4/tcp_syncookies", "0", 0);
    check("net/ipv4/tcp_rfc1337", "1", 1);
    check("net/ipv4/tcp_rfc1337", "0", 1);
    check("net/ipv4/conf/all/rp_filter", "1", 1);
    check("net/ipv4/conf/default/rp_filter", "1", 1);
    check("net/ipv4/conf/all/rp_filter", "3", 0);
    check("net/ipv4/conf/all/accept_redirects", "0", 1);
    check("net/ipv4/conf/default/accept_redirects", "1", 0);
    check("net/ipv4/conf/all/secure_redirects", "0", 1);
    check("net/ipv4/conf/default/secure_redirects", "0", 1);
    check("net/ipv4/conf/all/accept_source_route", "0", 1);
    check("net/ipv4/conf/default/accept_source_route", "0", 1);
    check("net/ipv6/conf/all/accept_redirects", "0", 1);
    check("net/ipv6/conf/default/accept_source_route", "0", 1);
    check("net/ipv6/conf/default/use_tempaddr", "2", 0);
    check("net/ipv6/conf/all/use_tempaddr", "0", 1);
    check("kernel/panic", "120", 1);
    check("kernel/panic", "0", 1);
    if (put("kernel/unprivileged_bpf_disabled", "1") != 0 || put("kernel/unprivileged_bpf_disabled", "0") != EOPNOTSUPP)
        fail("kernel.unprivileged_bpf_disabled: 1 taken, 0 refused");
    /* ping_group_range: 1000 only; a gid outside it: EACCES */
    check("net/ipv4/ping_group_range", "1000\t1000", 1);
    if (ping_as(1000) != 1)
        fail("a ping socket for group 1000 in 1000-1000");
    if (ping_as(2000) != 0)
        fail("no ping socket (EACCES) for group 2000 outside 1000-1000");
    if (put("net/ipv4/ping_group_range", "0 2147483647") != 0 || ping_as(2000) != 1)
        fail("ping_group_range back to everyone");
    if (put("net/ipv4/ping_group_range", "1 x") != EINVAL)
        fail("ping_group_range \"1 x\": EINVAL");
    hotplug_check();
    put("net/ipv4/conf/all/rp_filter", "0");
    put("net/ipv4/conf/default/rp_filter", "0");
    put("net/ipv4/tcp_rfc1337", "0");
    if (fails)
        printf("sysctltest: %d checks failed\n", fails);
    else
        printf("sysctltest: ok\n");
    return fails != 0;
}
