/* Rainyday: file capabilities (security.capability) at exec, as root, in the
   directory given (or /tmp; not a nosuid one). A copy of this program with capabilities
   on it is run by another user: the permitted set is (bounding & fP) |
   (inheritable & fI), effective only with the file's effective bit, and
   AT_SECURE set; a capability the bounding set withholds makes an
   effective program fail to run (EPERM); a set-user-id-root program with
   capabilities run by someone else gets those, not root's all; root gets
   everything. Writing the file or giving it to another owner takes its
   capabilities away, and a write by someone else its set-user-id bit.
   Prints "fcaptest: ok". */
#define _GNU_SOURCE
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("fcaptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static void caps(uint64_t *perm, uint64_t *eff, uint64_t *inh)
{
    struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct d[2];
    syscall(SYS_capget, &h, d);
    *perm = d[0].permitted | (uint64_t)d[1].permitted << 32;
    *eff = d[0].effective | (uint64_t)d[1].effective << 32;
    *inh = d[0].inheritable | (uint64_t)d[1].inheritable << 32;
}

static int set_caps(const char *path, uint32_t perm, uint32_t inh, int effective)
{
    struct vfs_cap_data v = { htole32(VFS_CAP_REVISION_2 | (effective ? VFS_CAP_FLAGS_EFFECTIVE : 0)),
                              { { htole32(perm), htole32(inh) }, { 0, 0 } } };
    return setxattr(path, "security.capability", &v, XATTR_CAPS_SZ_2, 0);
}

struct seen {
    int status, err;
    uint64_t perm, eff;
    unsigned long secure, euid;
};

/* run path ("show") as uid 1000; before that, keep inh in the inheritable
   set, and drop drop_bset from the bounding one */
static struct seen run_as_user(const char *path, int user, uint64_t inh, int drop_bset)
{
    struct seen s = { -1, 0, 0, 0, 0, 0 };
    int pfd[2];
    if (pipe(pfd) < 0)
        exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        if (drop_bset >= 0 && prctl(PR_CAPBSET_DROP, drop_bset, 0, 0, 0) < 0)
            _exit(20);
        if (user) {
            prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0);
            if (setgroups(0, 0) || setgid(1000) || setuid(1000))
                _exit(21);
        }
        if (inh) {
            struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
            struct __user_cap_data_struct d[2];
            syscall(SYS_capget, &h, d);
            d[0].inheritable = (uint32_t)inh;
            d[0].effective = 0;
            if (syscall(SYS_capset, &h, d) < 0)
                _exit(22);
        }
        dup2(pfd[1], 1);
        execl(path, "fcap-child", "show", (char *)0);
        dprintf(1, "exec %d\n", errno);
        _exit(23);
    }
    close(pfd[1]);
    char buf[200] = "";
    int n = (int)read(pfd[0], buf, sizeof buf - 1);
    buf[n > 0 ? n : 0] = 0;
    close(pfd[0]);
    int st;
    waitpid(pid, &st, 0);
    s.status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (sscanf(buf, "exec %d", &s.err) != 1)
        sscanf(buf, "%llx %llx %lu %lu", (unsigned long long *)&s.perm, (unsigned long long *)&s.eff, &s.secure, &s.euid);
    return s;
}

static int copy(const char *to)
{
    unlink(to);
    int in = open("/proc/self/exe", O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    ssize_t k;
    while (in >= 0 && out >= 0 && (k = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)k) != k)
            return -1;
    close(in);
    close(out);
    return in >= 0 && out >= 0 ? chmod(to, 0755) : -1;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "show") == 0) {
        uint64_t p, e, i;
        caps(&p, &e, &i);
        printf("%lx %lx %lu %lu\n", (unsigned long)p, (unsigned long)e, getauxval(AT_SECURE),
               (unsigned long)geteuid());
        return 0;
    }
    if (geteuid() != 0) {
        printf("fcaptest: ok (not root: nothing to try)\n");
        return 0;
    }
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char bin[256];
    snprintf(bin, sizeof bin, "%s/fcap.%d", dir, getpid());
    check("copy", copy(bin) == 0);
    const uint64_t RAW = 1ULL << CAP_NET_RAW, BIND = 1ULL << CAP_NET_BIND_SERVICE,
                   KILL = 1ULL << CAP_KILL;

    /* permitted and effective */
    check("set caps", set_caps(bin, (uint32_t)RAW, 0, 1) == 0);
    struct seen s = run_as_user(bin, 1, 0, -1);
    check("effective program", s.status == 0 && s.perm == RAW && s.eff == RAW && s.secure == 1 && s.euid == 1000);
    if (!(s.status == 0 && s.perm == RAW && s.eff == RAW))
        printf("fcaptest: got status %d perm %lx eff %lx secure %lu\n", s.status, (unsigned long)s.perm,
               (unsigned long)s.eff, s.secure);
    check("set caps 2", set_caps(bin, (uint32_t)RAW, 0, 0) == 0);
    s = run_as_user(bin, 1, 0, -1);
    check("not effective", s.status == 0 && s.perm == RAW && s.eff == 0 && s.secure == 1);

    /* inheritable: had only by a process that has it in its own */
    check("set caps 3", set_caps(bin, 0, (uint32_t)BIND, 1) == 0);
    s = run_as_user(bin, 1, BIND, -1);
    check("inherited", s.status == 0 && s.perm == BIND && s.eff == BIND);
    s = run_as_user(bin, 1, 0, -1);
    check("not inherited", s.status == 0 && s.perm == 0 && s.eff == 0);

    /* the bounding set withholding it: no run */
    check("set caps 4", set_caps(bin, (uint32_t)RAW, 0, 1) == 0);
    s = run_as_user(bin, 1, 0, CAP_NET_RAW);
    check("bounding set", s.status == 23 && s.err == EPERM);
    s = run_as_user(bin, 1, 0, CAP_KILL);           /* another one: fine */
    check("other bound", s.status == 0 && s.perm == RAW);

    /* root: everything */
    s = run_as_user(bin, 0, 0, -1);
    check("root", s.status == 0 && (s.perm & (RAW | KILL | BIND)) == (RAW | KILL | BIND) &&
                  (s.eff & KILL) && s.secure == 0);

    /* set-user-id root, with capabilities, run by someone else */
    check("suid", chown(bin, 0, 0) == 0 && set_caps(bin, (uint32_t)RAW, 0, 1) == 0 && chmod(bin, 04755) == 0);
    s = run_as_user(bin, 1, 0, -1);
    check("suid root with caps", s.status == 0 && s.euid == 0 && s.perm == RAW && s.eff == RAW);

    /* changed: the capabilities go; a write by another, the s-bit too */
    int fd = open(bin, O_WRONLY | O_APPEND);
    check("write", fd >= 0 && write(fd, "", 1) == 1);
    close(fd);
    char v[64];
    check("write drops caps", getxattr(bin, "security.capability", v, sizeof v) == -1 && errno == ENODATA);
    struct stat st;
    check("root keeps s-bit", stat(bin, &st) == 0 && (st.st_mode & 04000));
    check("set caps 5", set_caps(bin, (uint32_t)RAW, 0, 1) == 0);
    check("chown drops caps", chown(bin, 0, 0) == 0 && getxattr(bin, "security.capability", v, sizeof v) == -1 &&
                              errno == ENODATA);
    chmod(bin, 04777);
    pid_t pid = fork();
    if (pid == 0) {
        if (setgroups(0, 0) || setgid(1000) || setuid(1000))
            _exit(9);
        int w = open(bin, O_WRONLY | O_APPEND);
        _exit(w >= 0 && write(w, "", 1) == 1 ? 0 : 8);
    }
    int ws;
    waitpid(pid, &ws, 0);
    check("another's write drops s-bit", WIFEXITED(ws) && WEXITSTATUS(ws) == 0 && stat(bin, &st) == 0 &&
                                         !(st.st_mode & 04000));
    check("bad form", setxattr(bin, "security.capability", "xx", 2, 0) == -1 && errno == EINVAL);

    unlink(bin);
    if (!bad)
        printf("fcaptest: ok\n");
    return bad;
}
