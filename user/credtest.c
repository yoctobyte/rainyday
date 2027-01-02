/* Rainyday: users and permissions. Run as root: it sets up files, then a child
   becomes uid/gid 1000 and checks what it may and may not do; a set-user-id
   copy of itself shows the effective id changing at exec.
   Prints "credtest: ok".   credtest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/fsuid.h>

static int bad;

static void expect(const char *what, int got, int want_errno)
{
    int ok = want_errno ? (got == -1 && errno == want_errno) : got != -1;
    if (!ok) {
        printf("credtest: FAIL %s: got %d errno %d, wanted %s%d\n", what, got,
               got == -1 ? errno : 0, want_errno ? "errno " : "", want_errno);
        bad = 1;
    }
}

static char base[200], path[300];

static const char *at(const char *name)
{
    snprintf(path, sizeof path, "%s/%s", base, name);
    return path;
}

static void make(const char *name, int mode)
{
    int fd = open(at(name), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        if (write(fd, "data\n", 5) != 5)
            bad = 1;
        close(fd);
    }
    chmod(at(name), mode);
}

static int as_user(void)
{
    gid_t extra = 2000;
    expect("setgroups", setgroups(1, &extra), 0);
    expect("setgid", setgid(1000), 0);
    expect("setuid", setuid(1000), 0);
    uid_t r, e, s;
    getresuid(&r, &e, &s);
    if (r != 1000 || e != 1000 || s != 1000 || getgid() != 1000 || getegid() != 1000)
        printf("credtest: FAIL ids %u %u %u gid %u\n", r, e, s, getgid()), bad = 1;
    gid_t groups[4];
    if (getgroups(4, groups) != 1 || groups[0] != 2000)
        printf("credtest: FAIL getgroups\n"), bad = 1;

    expect("setuid back to root", setuid(0), EPERM);
    expect("open a 0600 root file", open(at("secret"), O_RDONLY), EACCES);
    expect("read a 0644 root file", open(at("public"), O_RDONLY), 0);
    expect("write a 0644 root file", open(at("public"), O_WRONLY), EACCES);
    expect("write a group-2000 0660 file", open(at("group"), O_RDWR), 0);
    expect("create in a 0755 root dir", open(at("closed/new"), O_WRONLY | O_CREAT, 0644), EACCES);
    expect("search a 0700 root dir", open(at("private/inside"), O_RDONLY), EACCES);
    expect("create in a sticky 1777 dir", open(at("sticky/mine"), O_WRONLY | O_CREAT, 0644), 0);
    expect("delete root's file in a sticky dir", unlink(at("sticky/roots")), EPERM);
    expect("delete one's own file there", unlink(at("sticky/mine")), 0);
    expect("chmod root's file", chmod(at("public"), 0666), EPERM);
    expect("chown a file", chown(at("public"), 1000, 1000), EPERM);
    expect("execute a 0644 file", execl(at("public"), "public", (char *)0), EACCES);
    expect("access W on a 0644 root file", access(at("public"), W_OK), EACCES);
    expect("access R on it", access(at("public"), R_OK), 0);
    expect("signal init", kill(1, SIGTERM), EPERM);
    /* a socket's peer credentials carry the ids */
    int sv[2];
    struct ucred uc;
    socklen_t ul = sizeof uc;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0 ||
        getsockopt(sv[0], SOL_SOCKET, SO_PEERCRED, &uc, &ul) < 0 || uc.uid != 1000 ||
        uc.gid != 1000 || uc.pid != getpid())
        printf("credtest: FAIL SO_PEERCRED\n"), bad = 1;
    expect("mount", mount("none", base, "tmpfs", 0, 0), EPERM);
    expect("mknod a device", mknod(at("sticky/dev"), S_IFCHR | 0600, makedev(1, 3)), EPERM);

    /* a file one owns: chmod and a group of one's own */
    expect("create in the sticky dir", open(at("sticky/own"), O_WRONLY | O_CREAT, 0600), 0);
    struct stat st;
    stat(at("sticky/own"), &st);
    if (st.st_uid != 1000 || st.st_gid != 1000)
        printf("credtest: FAIL new file owned by %u:%u\n", st.st_uid, st.st_gid), bad = 1;
    expect("chmod one's own file", chmod(at("sticky/own"), 0640), 0);
    expect("chgrp to one's own group", chown(at("sticky/own"), -1, 2000), 0);
    expect("chgrp to another group", chown(at("sticky/own"), -1, 3000), EPERM);

    /* a set-user-id root program: the effective id becomes 0 */
    pid_t pid = fork();
    if (pid == 0) {
        execl(at("suid"), "suid", "--report", (char *)0);
        _exit(99);
    }
    int status;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 42)
        printf("credtest: FAIL set-user-id exec: status %#x\n", status), bad = 1;
    return bad;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--report") == 0)
        return getuid() == 1000 && geteuid() == 0 ? 42 : 1;   /* as the set-uid copy */
    snprintf(base, sizeof base, "%s/credtest", argc > 1 ? argv[1] : "/tmp");
    if (getuid() != 0) {
        printf("credtest: run it as root\n");
        return 1;
    }
    mkdir(base, 0755);
    chmod(base, 0755);
    make("secret", 0600);
    make("public", 0644);
    make("group", 0660);
    if (chown(at("group"), 0, 2000) < 0)
        bad = 1;
    mkdir(at("closed"), 0755);
    mkdir(at("private"), 0700);
    make("private/inside", 0644);
    mkdir(at("sticky"), 01777);
    chmod(at("sticky"), 01777);
    make("sticky/roots", 0644);
    /* the set-uid copy of this program */
    int in = open("/proc/self/exe", O_RDONLY), out = open(at("suid"), O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n)
            bad = 1;
    close(in);
    close(out);
    chmod(at("suid"), 04755);

    pid_t pid = fork();
    if (pid == 0)
        _exit(as_user());
    int status;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        bad = 1;
    /* setfsuid(-1) asks: root keeps fsuid 0 and its file capabilities
       (gdm's worker asks, then opens a VT) */
    if (setfsuid(-1) != 0 || setfsuid(-1) != 0 || setfsgid(-1) != 0 || setfsgid(-1) != 0) {
        printf("credtest: FAIL setfsuid(-1) changed the id\n");
        bad = 1;
    }
    /* many supplementary groups (K10: 32 at most before; Linux 65536):
       the last of 1000 still lets one in, a fork's child sets its own
       without changing its parent's, 65537 is EINVAL */
    {
        pid_t c = fork();
        if (c == 0) {
            static gid_t g[65537], back[1000];
            for (int i = 0; i < 65537; i++)
                g[i] = 3000 + i;
            if (setgroups(65537, g) != -1 || errno != EINVAL)
                _exit(2);
            if (setgroups(65536, g) != 0 || getgroups(0, 0) != 65536)
                _exit(3);
            if (setgroups(1000, g) != 0 || getgroups(1000, back) != 1000 || back[999] != 3999 ||
                getgroups(999, back) != -1)
                _exit(4);
            make("grp1000", 0040);
            if (chown(at("grp1000"), 0, 3999) != 0)
                _exit(5);
            pid_t k = fork();
            if (k == 0) {
                gid_t one = 7;
                _exit(setgroups(1, &one) == 0 && getgroups(0, 0) == 1 ? 0 : 1);
            }
            int ks;
            waitpid(k, &ks, 0);
            if (!WIFEXITED(ks) || WEXITSTATUS(ks) != 0 || getgroups(0, 0) != 1000)
                _exit(6);
            if (setgid(1000) != 0 || setuid(1000) != 0)
                _exit(7);
            int fd = open(at("grp1000"), O_RDONLY);
            _exit(fd >= 0 ? 0 : 8);
        }
        int st;
        waitpid(c, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            printf("credtest: FAIL many groups (%d)\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
            bad = 1;
        }
        unlink(at("grp1000"));
    }
    if (!bad)
        printf("credtest: ok\n");
    return bad;
}
