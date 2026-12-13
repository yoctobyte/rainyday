/* Rainyday: who may move processes between cgroups (cgroup v2, as Linux):
   the writer needs write access to cgroup.procs of the common ancestor
   of the process's cgroup and the target, so a user given a subtree
   (chown, systemd's delegation) moves its own processes inside it, and
   cannot pull another user's process in (and then cgroup.kill it), nor
   start a child in a cgroup that is not its (clone3 CLONE_INTO_CGROUP).
   The pids controller: listed at the root, its files in the children
   once "+pids" is in the parent's subtree_control (gone with "-pids"); a
   fork past pids.max fails with EAGAIN, counted in pids.events;
   pids.current and pids.peak; "+pids" in a cgroup holding processes and
   an unknown controller refused. Cgroup namespaces: paths from the
   namespace's root, a cgroup2 mounted inside rooted there. As root. Prints "cgrouptest: ok". */
#define _GNU_SOURCE
#include <sched.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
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

static int put_text(const char *file, const char *t)
{
    int fd = open(file, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, t, strlen(t)) == (ssize_t)strlen(t) ? 0 : -1;
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

static int read_text(const char *file, char *b, size_t n)
{
    int fd = open(file, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t k = read(fd, b, n - 1);
    close(fd);
    b[k > 0 ? k : 0] = 0;
    return k < 0 ? -1 : 0;
}

/* the pids controller */
/* cpu.stat: a child's CPU time stays with the cgroup after it exits (and
   counts in the root's); what systemd shows as a unit's CPU usage */
static unsigned long long usage(const char *file)
{
    char b[256];
    if (read_text(file, b, sizeof b) < 0)
        return 0;
    char *u = strstr(b, "usage_usec ");
    return u && strstr(b, "user_usec ") && strstr(b, "system_usec ") ? strtoull(u + 11, 0, 10) : 0;
}

static void cpustat(void)
{
    check("mkdir c", mkdir(CG "/c", 0755) == 0);
    check("cpu.stat at the root", usage(CG "/cpu.stat") > 0);
    unsigned long long before = usage(CG "/c/cpu.stat");
    int go[2];
    check("pipe", pipe(go) == 0);
    pid_t c = fork();
    if (c == 0) {
        char x;
        close(go[1]);
        if (read(go[0], &x, 1) != 1)
            _exit(1);
        struct timespec t0, t;
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t0);
        do                              /* (200 ms of CPU) */
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
        while ((t.tv_sec - t0.tv_sec) * 1000000000L + (t.tv_nsec - t0.tv_nsec) < 200000000L);
        _exit(0);
    }
    close(go[0]);
    check("into c", put_pid(CG "/c/cgroup.procs", c) == 0);
    check("go", write(go[1], "g", 1) == 1);
    close(go[1]);
    waitpid(c, 0, 0);
    unsigned long long after = usage(CG "/c/cpu.stat");
    if (after < before + 150000)
        printf("cgrouptest: cpu.stat usage %llu -> %llu\n", before, after);
    check("its CPU time stays in cpu.stat", after >= before + 150000);
    check("rmdir c", rmdir(CG "/c") == 0);

    /* a cgroup with a child cgroup but no controllers on for it takes
       processes (only subtree_control makes it EBUSY, as Linux) */
    check("mkdir c/k", mkdir(CG "/c", 0755) == 0 && mkdir(CG "/c/k", 0755) == 0);
    pid_t k = fork();
    if (k == 0) {
        pause();
        _exit(0);
    }
    check("into c, which has a child", put_pid(CG "/c/cgroup.procs", k) == 0);
    check("and on into c/k", put_pid(CG "/c/k/cgroup.procs", k) == 0);
    check("back to the root", put_pid(CG "/cgroup.procs", k) == 0);
    kill(k, SIGKILL);
    waitpid(k, 0, 0);
    check("rmdir c/k, c", rmdir(CG "/c/k") == 0 && rmdir(CG "/c") == 0);
}

static void pids(void)
{
    char b[64];
    check("pids listed at the root", read_text(CG "/cgroup.controllers", b, sizeof b) == 0 && strcmp(b, "pids\n") == 0);
    check("mkdir p", mkdir(CG "/p", 0755) == 0);
    check("no pids.max before +pids", access(CG "/p/pids.max", F_OK) < 0 && errno == ENOENT);
    check("p lists nothing", read_text(CG "/p/cgroup.controllers", b, sizeof b) == 0 && strcmp(b, "\n") == 0);
    check("an unknown controller", put_text(CG "/cgroup.subtree_control", "+cpu") < 0 && errno == ENOENT);
    check("+pids at the root", put_text(CG "/cgroup.subtree_control", "+pids") == 0);
    check("root's subtree_control", read_text(CG "/cgroup.subtree_control", b, sizeof b) == 0 && strcmp(b, "pids\n") == 0);
    check("p's pids.max", read_text(CG "/p/pids.max", b, sizeof b) == 0 && strcmp(b, "max\n") == 0);
    check("p lists pids", read_text(CG "/p/cgroup.controllers", b, sizeof b) == 0 && strcmp(b, "pids\n") == 0);
    check("set pids.max", put_text(CG "/p/pids.max", "3") == 0 && read_text(CG "/p/pids.max", b, sizeof b) == 0 &&
          strcmp(b, "3\n") == 0);
    int go[2], res[2];
    if (pipe(go) < 0 || pipe(res) < 0)
        return;
    pid_t c = fork();
    if (c == 0) {                       /* in p: itself and two children fit, a third does not */
        char ch;
        if (read(go[0], &ch, 1) != 1)
            _exit(9);
        pid_t k[3];
        int made = 0, e = 0;
        for (int i = 0; i < 3; i++) {
            k[i] = fork();
            if (k[i] == 0) {
                pause();
                _exit(0);
            }
            if (k[i] > 0)
                made++;
            else
                e = errno;
        }
        char t[64];
        int n = snprintf(t, sizeof t, "%d %d", made, e);
        if (write(res[1], t, (size_t)n) != n)
            _exit(8);
        if (read(go[0], &ch, 1) != 1)   /* (until the parent has read the counts) */
            _exit(9);
        for (int i = 0; i < 3; i++)
            if (k[i] > 0) {
                kill(k[i], SIGKILL);
                waitpid(k[i], 0, 0);
            }
        _exit(0);
    }
    check("into p", put_pid(CG "/p/cgroup.procs", c) == 0);
    if (write(go[1], "g", 1) != 1)
        bad = 1;
    char t[64] = { 0 };
    ssize_t n = read(res[0], t, sizeof t - 1);
    int made = -1, e = 0;
    if (n > 0)
        sscanf(t, "%d %d", &made, &e);
    check("two forks fit, the third EAGAIN", made == 2 && e == EAGAIN);
    check("pids.current 3", read_text(CG "/p/pids.current", b, sizeof b) == 0 && strcmp(b, "3\n") == 0);
    check("pids.events max 1", read_text(CG "/p/pids.events", b, sizeof b) == 0 && strcmp(b, "max 1\n") == 0);
    check("+pids in p with processes", put_text(CG "/p/cgroup.subtree_control", "+pids") < 0 && errno == EBUSY);
    if (write(go[1], "g", 1) != 1)
        bad = 1;
    waitpid(c, 0, 0);
    check("pids.current 0", read_text(CG "/p/pids.current", b, sizeof b) == 0 && strcmp(b, "0\n") == 0);
    check("pids.peak 3", read_text(CG "/p/pids.peak", b, sizeof b) == 0 && strcmp(b, "3\n") == 0);
    check("-pids at the root", put_text(CG "/cgroup.subtree_control", "-pids") == 0);
    check("pids.max gone", access(CG "/p/pids.max", F_OK) < 0 && errno == ENOENT);
    check("rmdir p", rmdir(CG "/p") == 0);
}

struct clone_args_ {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls,
             set_tid, set_tid_size, cgroup;
};

/* the first line of /proc/<pid>/cgroup (pid 0: self), its path after "0::" */
static void cg_line(int pid, char *out, size_t n)
{
    char f[64], l[256];
    snprintf(f, sizeof f, pid ? "/proc/%d/cgroup" : "/proc/self/cgroup", pid);
    out[0] = 0;
    FILE *fp = fopen(f, "r");
    if (fp && fgets(l, sizeof l, fp) && strncmp(l, "0::", 3) == 0) {
        l[strcspn(l, "\n")] = 0;
        snprintf(out, n, "%s", l + 3);
    }
    if (fp)
        fclose(fp);
}

/* cgroup namespaces: a child in ns/a unshares one; it sees itself at "/",
   a cgroup it moves into as "/sub", its parent's cgroup as "/.."; a
   cgroup2 it mounts (in a mount namespace of its own) is rooted at ns/a;
   from outside, its whole path */
static void cgns(void)
{
    check("cgns: mkdir", mkdir(CG "/ns", 0755) == 0 && mkdir(CG "/ns/a", 0755) == 0);
    int up[2], down[2];
    if (pipe(up) < 0 || pipe(down) < 0)
        return;
    pid_t c = fork();
    if (c == 0) {
        char x, got[256];
        close(up[0]);
        close(down[1]);
        if (read(down[0], &x, 1) != 1)
            _exit(1);
        if (unshare(CLONE_NEWCGROUP) < 0)
            _exit(2);
        cg_line(0, got, sizeof got);
        if (strcmp(got, "/") != 0) {
            printf("cgrouptest: in the namespace: '%s'\n", got);
            _exit(3);
        }
        cg_line(getppid(), got, sizeof got);
        if (strcmp(got, "/../..") != 0) {       /* (the parent: in the root cgroup, two up) */
            printf("cgrouptest: the parent seen: '%s'\n", got);
            _exit(4);
        }
        if (unshare(CLONE_NEWNS) < 0 || mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) < 0)
            _exit(5);
        mkdir("/tmp/cgns", 0755);
        if (mount("none", "/tmp/cgns", "cgroup2", 0, 0) < 0)
            _exit(6);
        if (mkdir("/tmp/cgns/sub", 0755) < 0)
            _exit(7);
        struct stat st;
        if (stat("/tmp/cgns/ns", &st) == 0)
            _exit(8);                   /* (the whole tree: not rooted at its cgroup) */
        if (put_pid("/tmp/cgns/sub/cgroup.procs", getpid()) < 0)
            _exit(9);
        cg_line(0, got, sizeof got);
        if (strcmp(got, "/sub") != 0) {
            printf("cgrouptest: moved: '%s'\n", got);
            _exit(10);
        }
        if (write(up[1], "m", 1) != 1)
            _exit(11);
        if (read(down[0], &x, 1) != 1)
            _exit(12);
        put_pid("/tmp/cgns/cgroup.procs", getpid());
        rmdir("/tmp/cgns/sub");
        umount("/tmp/cgns");
        _exit(0);
    }
    close(up[1]);
    close(down[0]);
    check("cgns: into ns/a", put_pid(CG "/ns/a/cgroup.procs", c) == 0);
    char x, got[256];
    check("cgns: go", write(down[1], "g", 1) == 1);
    if (read(up[0], &x, 1) == 1) {
        cg_line(c, got, sizeof got);
        check("cgns: from outside, the whole path", strcmp(got, "/ns/a/sub") == 0);
        if (strcmp(got, "/ns/a/sub"))
            printf("cgrouptest: outside: '%s'\n", got);
    }
    check("cgns: done", write(down[1], "d", 1) == 1);
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        printf("cgrouptest: cgns child %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("cgns: the child", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir(CG "/ns/a/sub");
    rmdir(CG "/ns/a");
    rmdir(CG "/ns");
}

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
    pids();
    cpustat();
    cgns();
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
