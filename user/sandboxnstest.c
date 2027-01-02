/* sandboxnstest (ticket 0209): the sandbox-only user namespace. As nobody:
   - before: no user namespace kinds beyond the sandbox ones, no chroot;
   - unshare(USER | NET | IPC) works; mount, UTS, cgroup, time do not;
   - no_new_privs is set by it; the capability sets are full, as Linux
     gives them, and count for nothing (setuid, kill, chown, open refused);
   - uid_map / gid_map: only its own id, once; gid_map after "deny";
   - mount and sethostname are refused; the network is empty (no eth0);
   - a new pid namespace: its first child is pid 1;
   - chroot to an empty directory works, and nothing is seen there;
   - max_user_namespaces 0 refuses it (ENOSPC), as Linux.
   Rainyday's model, not Linux's (Linux grants more in a user namespace). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
#include <linux/capability.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("sandboxnstest: FAIL %s (errno %d)\n", what, errno);
        bad++;
    }
}

static int put(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1;
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

/* the sets Linux gives in a new user namespace: full (and here they count for nothing) */
static int caps_full(void)
{
    struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct d[2];
    if (syscall(SYS_capget, &h, d))
        return 0;
    return (d[0].effective & (1u << CAP_SYS_ADMIN)) && (d[0].permitted & (1u << CAP_SYS_CHROOT));
}

static int caps_none(void)
{
    struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct d[2];
    if (syscall(SYS_capget, &h, d))
        return 0;
    return !d[0].effective && !d[1].effective && !d[0].permitted && !d[1].permitted;
}

/* (dumpable again after the change of ids, as a program started as nobody
   is: else /proc/self's files are root's, here as on Linux) */
static int as_nobody(void)
{
    return setgroups(0, 0) == 0 && setgid(65534) == 0 && setuid(65534) == 0 &&
           prctl(PR_SET_DUMPABLE, 1, 0, 0, 0) == 0;
}

/* the child's part, as nobody; its exit status: the failures */
static int sandbox(void)
{
    check("nobody", as_nobody());
    errno = 0;
    check("chroot before: refused", chroot("/tmp/sbx-empty") == -1 && errno == EPERM);
    check("a mount namespace: refused", unshare(CLONE_NEWUSER | CLONE_NEWNS) == -1 && errno == EPERM);
    check("a UTS namespace: refused", unshare(CLONE_NEWUSER | CLONE_NEWUTS) == -1 && errno == EPERM);
    check("a cgroup namespace: refused", unshare(CLONE_NEWUSER | CLONE_NEWCGROUP) == -1 && errno == EPERM);
    check("a network namespace alone: refused", unshare(CLONE_NEWNET) == -1 && errno == EPERM);
    check("no no_new_privs yet", prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 0);
    /* clone's way in (Firefox's): the child has the full sets there */
#ifdef __s390x__                        /* (the stack first there) */
    pid_t cl = (pid_t)syscall(SYS_clone, 0, CLONE_NEWUSER | SIGCHLD, 0, 0, 0);
#else
    pid_t cl = (pid_t)syscall(SYS_clone, CLONE_NEWUSER | SIGCHLD, 0, 0, 0, 0);
#endif
    if (cl == 0)
        _exit(caps_full() && prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1 ? 0 : 1);
    int cls;
    check("clone(CLONE_NEWUSER): the child's sets full, no_new_privs", cl > 0 && waitpid(cl, &cls, 0) == cl && WIFEXITED(cls) && WEXITSTATUS(cls) == 0);
    check("user, net, ipc", unshare(CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWIPC) == 0);
    check("no_new_privs set", prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1);
    check("the sets full, as Linux", caps_full());
    errno = 0;
    check("uid_map 0 -> nobody: refused", put("/proc/self/uid_map", "0 65534 1\n") == -1 && errno == EPERM);
    check("uid_map of another id: refused", put("/proc/self/uid_map", "1000 1000 1\n") == -1 && errno == EPERM);
    check("uid_map, its own", put("/proc/self/uid_map", "65534 65534 1\n") == 0);
    errno = 0;
    check("gid_map before setgroups deny: refused", put("/proc/self/gid_map", "65534 65534 1\n") == -1 && errno == EPERM);
    check("setgroups deny", put("/proc/self/setgroups", "deny") == 0);
    check("gid_map, its own", put("/proc/self/gid_map", "65534 65534 1\n") == 0);
    check("still full", caps_full());
    errno = 0;
    check("setuid(0): refused", setuid(0) == -1 && (errno == EPERM || errno == EINVAL));   /* (EINVAL: 0 not mapped, as Linux) */
    errno = 0;
    check("kill init: refused", kill(1, 0) == -1 && errno == EPERM);   /* (0: the check alone; SIGCONT would go in init's session) */
    errno = 0;
    check("chown a root file: refused", chown("/tmp/sbx-secret", 65534, 65534) == -1 && errno == EPERM);
    errno = 0;
    check("open a root-only file: refused", open("/tmp/sbx-secret", O_RDONLY) == -1 && errno == EACCES);
    check("drop from the bounding set", prctl(PR_CAPBSET_DROP, CAP_SYS_ADMIN, 0, 0, 0) == 0);
    pid_t d = fork();               /* (dropping all, in a child: the rest keeps its sets) */
    if (d == 0) {
        bad = 0;
        check("drop all", ({ struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
                             struct __user_cap_data_struct d[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
                             syscall(SYS_capset, &h, d) == 0 && caps_none(); }));
        pid_t k = fork();               /* (a child does not get them back: only making or joining gives them) */
        if (k == 0)
            _exit(caps_none() ? 0 : 1);
        int ks;
        check("its child has none either", k > 0 && waitpid(k, &ks, 0) == k && WIFEXITED(ks) && WEXITSTATUS(ks) == 0);
        _exit(bad ? 1 : 0);
    }
    int ds;
    check("dropped all, its child none either", d > 0 && waitpid(d, &ds, 0) == d && WIFEXITED(ds) && WEXITSTATUS(ds) == 0);
    errno = 0;
    check("mount: refused", mount("none", "/tmp", "tmpfs", 0, 0) == -1 && errno == EPERM);
    check("sethostname: refused", sethostname("x", 1) == -1 && errno == EPERM);
    check("the network is empty", if_nametoindex("eth0") == 0);
    check("a pid namespace inside it", unshare(CLONE_NEWPID) == 0);
    int ev = eventfd(0, 0);
    pid_t c = fork();
    if (c == 0) {                   /* (Chromium's zygote: pid 1, the outer /proc, then a chroot) */
        int pf = open("/proc", O_RDONLY | O_DIRECTORY);
        int a = pf >= 0 ? openat(pf, "self/fd/", O_RDONLY | O_DIRECTORY) : -1;
        int ok = getpid() == 1 && a >= 0 && chroot("/tmp/sbx-empty") == 0 && chdir("/") == 0;
        int b = ok ? openat(pf, "self/fd/", O_RDONLY | O_DIRECTORY) : -1;
        /* its descriptors stat by the links, the root gone (Chromium's HasOpenDirectory) */
        char nm[16];
        struct stat sb;
        snprintf(nm, sizeof nm, "%d", ev);
        int st0 = b >= 0 && fstatat(b, "0", &sb, 0) == 0 && fstatat(b, nm, &sb, 0) == 0;
        _exit(!ok ? 1 : b < 0 ? 2 : !st0 ? 3 : 0);
    }
    int st;
    check("its first child is pid 1, sees /proc/self/fd", c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) != 1);
    check("... and still after a chroot (by a /proc descriptor)", WIFEXITED(st) && WEXITSTATUS(st) != 2);
    check("... its descriptors stat by their links there (fd 0, an eventfd)", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("a mount namespace inside: refused", unshare(CLONE_NEWNS) == -1 && errno == EPERM);
    check("chroot to an empty directory", chroot("/tmp/sbx-empty") == 0 && chdir("/") == 0);
    errno = 0;
    check("nothing seen there", open("/etc/passwd", O_RDONLY) == -1 && errno == ENOENT);
    return bad;
}

static int run(int (*f)(void))
{
    pid_t c = fork();
    if (c == 0) {
        bad = 0;                        /* (the child's own) */
        setvbuf(stdout, 0, _IONBF, 0);
        _exit(f() ? 1 : 0);
    }
    int st;
    return c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static int off(void)
{
    check("nobody", as_nobody());
    errno = 0;
    check("max_user_namespaces 0: ENOSPC", unshare(CLONE_NEWUSER) == -1 && errno == ENOSPC);
    return bad;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (access("/proc/sys/user/max_user_namespaces", F_OK)) {
        printf("sandboxnstest: no /proc/sys/user/max_user_namespaces (CONFIG_SANDBOX_NS=n?): skipped\n");
        printf("sandboxnstest: ok\n");
        return 0;
    }
    mkdir("/tmp/sbx-empty", 0755);
    int fd = open("/tmp/sbx-secret", O_CREAT | O_WRONLY, 0600);
    close(fd);
    check("the sandbox, as nobody", run(sandbox));
    check("turned off", put("/proc/sys/user/max_user_namespaces", "0\n") == 0);
    check("refused when off", run(off));
    check("turned on again", put("/proc/sys/user/max_user_namespaces", "1024\n") == 0);
    printf(bad ? "sandboxnstest: FAILED\n" : "sandboxnstest: ok\n");
    return bad != 0;
}
