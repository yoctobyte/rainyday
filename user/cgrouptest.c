/* Rainyday: who may move processes between cgroups (cgroup v2, as Linux):
   the writer needs write access to cgroup.procs of the common ancestor
   of the process's cgroup and the target, so a user given a subtree
   (chown, systemd's delegation) moves its own processes inside it, and
   cannot pull another user's process in (and then cgroup.kill it), nor
   start a child in a cgroup that is not its (clone3 CLONE_INTO_CGROUP).
   As root. Prints "cgrouptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define CG "/tmp/cgt"
#define USER 1000

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("cgrouptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int put_pid(const char *file, int pid)
{
    int fd = open(file, O_WRONLY);
    if (fd < 0)
        return -1;
    char b[16];
    int n = snprintf(b, sizeof b, "%d\n", pid);
    int r = write(fd, b, (size_t)n) == n ? 0 : -1;
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

/* is pid listed in file? */
static int listed(const char *file, int pid)
{
    FILE *f = fopen(file, "r");
    int v, found = 0;
    while (f && fscanf(f, "%d", &v) == 1)
        found |= v == pid;
    if (f)
        fclose(f);
    return found;
}

struct clone_args_ {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls,
             set_tid, set_tid_size, cgroup;
};

int main(void)
{
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0) < 0) {
        printf("cgrouptest: no cgroup2 (errno %d)\n", errno);
        return 1;
    }
    /* a: given to USER (directory and cgroup.procs), leaves a/x and a/y; z: root's */
    check("mkdir", mkdir(CG "/a", 0755) == 0 && mkdir(CG "/a/x", 0755) == 0 && mkdir(CG "/a/y", 0755) == 0 &&
          mkdir(CG "/z", 0755) == 0);
    check("delegate", chown(CG "/a", USER, USER) == 0 && chown(CG "/a/cgroup.procs", USER, USER) == 0 &&
          chown(CG "/a/x/cgroup.procs", USER, USER) == 0 && chown(CG "/a/y/cgroup.procs", USER, USER) == 0);
    /* a root process to be protected (in the root cgroup) */
    pid_t victim = fork();
    if (victim == 0) {
        pause();
        _exit(0);
    }
    /* the user's process, put in a by root */
    int go[2];
    if (pipe(go) < 0)
        return 1;
    pid_t u = fork();
    if (u == 0) {
        char c;
        if (read(go[0], &c, 1) != 1)
            _exit(9);
        if (setgid(USER) < 0 || setuid(USER) < 0)
            _exit(1);
        if (put_pid(CG "/a/x/cgroup.procs", victim) == 0 || errno != EACCES)
            _exit(2);                   /* (root's, from the root cgroup: refused) */
        if (put_pid(CG "/a/y/cgroup.procs", 0) < 0)
            _exit(3);                   /* (itself, a/x to a/y: inside its subtree) */
        if (!listed(CG "/a/y/cgroup.procs", getpid()))
            _exit(4);
        if (put_pid(CG "/a/y/cgroup.procs", victim) == 0 || errno != EACCES)
            _exit(5);
        int z = open(CG "/z", O_RDONLY | O_DIRECTORY);
        struct clone_args_ ca = { .flags = 0x200000000ULL, .exit_signal = SIGCHLD, .cgroup = (uint64_t)z };
        long c3 = syscall(435, &ca, sizeof ca);     /* clone3 CLONE_INTO_CGROUP into root's z */
        if (c3 == 0)
            _exit(0);
        if (c3 > 0) {
            waitpid((pid_t)c3, 0, 0);
            _exit(6);
        }
        if (errno != EACCES)
            _exit(7);
        int ab = open(CG "/a/x", O_RDONLY | O_DIRECTORY);
        ca.cgroup = (uint64_t)ab;       /* into its own a/x: allowed */
        c3 = syscall(435, &ca, sizeof ca);
        if (c3 == 0)
            _exit(0);
        if (c3 < 0)
            _exit(8);
        waitpid((pid_t)c3, 0, 0);
        _exit(0);
    }
    check("root moves the user's process", put_pid(CG "/a/x/cgroup.procs", u) == 0);
    if (write(go[1], "g", 1) != 1)
        bad = 1;
    int st;
    waitpid(u, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        printf("cgrouptest: user child %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("delegated moves", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("the root process stayed", !listed(CG "/a/x/cgroup.procs", victim) && !listed(CG "/a/y/cgroup.procs", victim));
    kill(victim, SIGKILL);
    waitpid(victim, 0, 0);
    rmdir(CG "/a/x");
    rmdir(CG "/a/y");
    rmdir(CG "/a");
    rmdir(CG "/z");
    umount(CG);
    rmdir(CG);
    if (!bad)
        printf("cgrouptest: ok\n");
    return bad;
}
