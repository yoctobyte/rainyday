/* Rainyday: pidfds, clone3, CLONE_PIDFD, execveat and unshare. A pidfd polls
   readable when its process exits (and hangs up when reaped), waitid
   takes it (P_PIDFD), signals go through it, descriptors come out of it;
   clone3 makes children and threads; execveat runs a file by descriptor or
   from a directory. Prints "pidtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <linux/sched.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef P_PIDFD
#define P_PIDFD 3
#endif
#ifndef PIDFD_NONBLOCK
#define PIDFD_NONBLOCK O_NONBLOCK
#endif
#ifndef PIDFD_THREAD
#define PIDFD_THREAD O_EXCL
#endif

/* (s390x: the stack comes first) */
#ifdef __s390x__
#define CLONE_RAW(flags, ptid) syscall(SYS_clone, 0, flags, ptid, 0, 0)
#else
#define CLONE_RAW(flags, ptid) syscall(SYS_clone, flags, 0, ptid, 0, 0)
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("pidtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int pidfd_open(pid_t pid, unsigned flags)
{
    return (int)syscall(SYS_pidfd_open, pid, flags);
}

static int ready(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    int n = poll(&p, 1, ms);
    return n == 1 ? p.revents : 0;
}

static volatile int got_sig, got_val;

static void on_usr1(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    got_sig = sig;
    got_val = si->si_value.sival_int;
}

static pid_t thread_tid;
static volatile int thread_go;

static void *thread_main(void *arg)
{
    (void)arg;
    thread_tid = gettid();
    while (!thread_go)
        usleep(1000);
    return 0;
}

/* a pidfd's "Pid:" in /proc/self/fdinfo (systemd's pidfd_get_pid); -2: none */
static int fdinfo_pid(int fd)
{
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", fd);
    FILE *f = fopen(path, "r");
    int pid = -2;
    if (!f)
        return -2;
    while (fgets(buf, sizeof buf, f))
        if (sscanf(buf, "Pid: %d", &pid) == 1)
            break;
    fclose(f);
    return pid;
}

static int fs_own;
static int fs_thread(void *a)
{
    (void)a;
    if (fs_own && syscall(SYS_unshare, CLONE_FS) < 0)
        return 1;
    syscall(SYS_umask, 027);
    return syscall(SYS_chdir, "/proc") < 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "exec-me") == 0)
        return 42;

    /* a child's pidfd: quiet while it runs, readable when it exits */
    pid_t c = fork();
    if (c == 0) {
        usleep(50000);
        _exit(7);
    }
    int pfd = pidfd_open(c, 0);
    check("pidfd_open", pfd >= 0);
    check("cloexec", (fcntl(pfd, F_GETFD) & FD_CLOEXEC) != 0);
    check("quiet while running", ready(pfd, 0) == 0);
    int ev = ready(pfd, 2000);
    check("readable at exit", (ev & POLLIN) && !(ev & POLLHUP));
    check("fdinfo: a zombie keeps its pid", fdinfo_pid(pfd) == c);
    siginfo_t si;
    memset(&si, 0, sizeof si);
    check("waitid P_PIDFD", waitid(P_PIDFD, pfd, &si, WEXITED) == 0 && si.si_pid == c &&
                            si.si_code == CLD_EXITED && si.si_status == 7);
    check("hangs up when reaped", (ready(pfd, 0) & POLLHUP) != 0);
    check("fdinfo: -1 once reaped", fdinfo_pid(pfd) == -1);
    check("reaped: ESRCH", syscall(SYS_pidfd_send_signal, pfd, 0, 0, 0) == -1 && errno == ESRCH);
    close(pfd);
    check("no such pid", pidfd_open(999999, 0) == -1 && errno == ESRCH);
    check("bad flags", pidfd_open(getpid(), 1) == -1 && errno == EINVAL);

    /* signals through it */
    c = fork();
    if (c == 0) {
        pause();
        _exit(0);
    }
    pfd = pidfd_open(c, PIDFD_NONBLOCK);
    check("nonblock", (fcntl(pfd, F_GETFL) & O_NONBLOCK) != 0);
    check("waitid nohang", waitid(P_PIDFD, pfd, &si, WEXITED | WNOHANG) == 0 && si.si_pid == 0);
    check("nonblock: EAGAIN", waitid(P_PIDFD, pfd, &si, WEXITED) == -1 && errno == EAGAIN);
    check("send signal", syscall(SYS_pidfd_send_signal, pfd, SIGTERM, 0, 0) == 0);
    ready(pfd, 2000);
    memset(&si, 0, sizeof si);
    check("killed", waitid(P_PIDFD, pfd, &si, WEXITED) == 0 && si.si_code == CLD_KILLED &&
                    si.si_status == SIGTERM);
    close(pfd);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_usr1;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    int me = pidfd_open(getpid(), 0);
    siginfo_t q;
    memset(&q, 0, sizeof q);
    q.si_signo = SIGUSR1;
    q.si_code = SI_QUEUE;
    q.si_pid = getpid();
    q.si_uid = getuid();
    q.si_value.sival_int = 99;
    check("send with info", syscall(SYS_pidfd_send_signal, me, SIGUSR1, &q, 0) == 0);
    check("info arrived", got_sig == SIGUSR1 && got_val == 99);
    q.si_signo = SIGUSR2;
    check("signo mismatch", syscall(SYS_pidfd_send_signal, me, SIGUSR1, &q, 0) == -1 && errno == EINVAL);
    check("not a pidfd", syscall(SYS_pidfd_send_signal, 0, SIGUSR1, 0, 0) == -1 && errno == EBADF);
    /* a made-up sender (si_code >= 0) only to its own process, never to a
       group (PIDFD_SIGNAL_PROCESS_GROUP, 4): its others would believe it */
    q.si_signo = SIGUSR1;
    q.si_code = SI_USER;
    check("forged info to a group", syscall(SYS_pidfd_send_signal, me, SIGUSR1, &q, 4) == -1 && errno == EPERM);

    /* a descriptor out of a process */
    int pp[2];
    check("pipe", pipe(pp) == 0);
    int dup1 = (int)syscall(SYS_pidfd_getfd, me, pp[1], 0);
    check("getfd", dup1 >= 0 && dup1 != pp[1] && (fcntl(dup1, F_GETFD) & FD_CLOEXEC));
    check("getfd works", write(dup1, "z", 1) == 1);
    char z = 0;
    check("getfd same pipe", read(pp[0], &z, 1) == 1 && z == 'z');
    check("getfd bad fd", syscall(SYS_pidfd_getfd, me, 999, 0) == -1 && errno == EBADF);
    close(dup1);

    /* threads: by PIDFD_THREAD only */
    pthread_t th;
    pthread_create(&th, 0, thread_main, 0);
    while (!thread_tid)
        usleep(1000);
    check("thread needs PIDFD_THREAD", pidfd_open(thread_tid, 0) == -1 && errno == ENOENT);
    int tfd = pidfd_open(thread_tid, PIDFD_THREAD);
    check("thread pidfd", tfd >= 0 && ready(tfd, 0) == 0);
    thread_go = 1;
    pthread_join(th, 0);
    check("thread gone", (ready(tfd, 1000) & POLLIN) != 0);
    close(tfd);
    close(me);

    /* clone3: a child with a pidfd and its tid where the parent wants it */
    int cfd = -1;
    pid_t ptid = 0;
    struct clone_args ca;
    memset(&ca, 0, sizeof ca);
    ca.flags = CLONE_PIDFD | CLONE_PARENT_SETTID;
    ca.pidfd = (uintptr_t)&cfd;
    ca.parent_tid = (uintptr_t)&ptid;
    ca.exit_signal = SIGCHLD;
    long r = syscall(SYS_clone3, &ca, sizeof ca);
    if (r == 0)
        _exit(5);
    check("clone3", r > 0 && cfd >= 0 && ptid == r);
    memset(&si, 0, sizeof si);
    check("clone3 child", waitid(P_PIDFD, cfd, &si, WEXITED) == 0 && si.si_pid == r && si.si_status == 5);
    close(cfd);
    ca.exit_signal = 0;
    ca.flags = 0x11;                    /* a signal in the flags: refused */
    check("clone3 flags", syscall(SYS_clone3, &ca, sizeof ca) == -1 && errno == EINVAL);
    check("clone3 small", syscall(SYS_clone3, &ca, 32) == -1 && errno == EINVAL);

    /* clone with CLONE_PIDFD: the descriptor where the parent tid would go */
    int cfd2 = -1;
    r = CLONE_RAW(CLONE_PIDFD | SIGCHLD, &cfd2);
    if (r == 0)
        _exit(6);
    check("clone pidfd", r > 0 && cfd2 >= 0);
    memset(&si, 0, sizeof si);
    check("clone child", waitid(P_PIDFD, cfd2, &si, WEXITED) == 0 && si.si_status == 6);
    close(cfd2);
    check("clone pidfd+settid", CLONE_RAW(CLONE_PIDFD | CLONE_PARENT_SETTID | SIGCHLD, &cfd2) == -1 && errno == EINVAL);

    /* execveat: the file by descriptor, and a path from a directory */
    int self = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    check("open self", self >= 0);
    char *args[] = { "pidtest", "exec-me", 0 };
    char *env[] = { 0 };
    c = fork();
    if (c == 0) {
        syscall(SYS_execveat, self, "", args, env, AT_EMPTY_PATH);
        _exit(1);
    }
    int st;
    waitpid(c, &st, 0);
    check("execveat fd", WIFEXITED(st) && WEXITSTATUS(st) == 42);
    int root = open("/", O_RDONLY | O_DIRECTORY);
    c = fork();
    if (c == 0) {
        syscall(SYS_execveat, root, "proc/self/exe", args, env, 0);
        _exit(1);
    }
    waitpid(c, &st, 0);
    check("execveat dir", WIFEXITED(st) && WEXITSTATUS(st) == 42);
    check("execveat nofollow", syscall(SYS_execveat, root, "proc/self/exe", args, env,
                                       AT_SYMLINK_NOFOLLOW) == -1 && errno == ELOOP);
    check("execveat empty", syscall(SYS_execveat, self, "", args, env, 0) == -1 && errno == ENOENT);
    close(self);
    close(root);

    /* threads share the working directory, root and umask, until one unshares them */
    {
        static char st2[65536] __attribute__((aligned(16)));
        char w[256] = "", was[256];
        int s2, r1;
        check("getcwd", getcwd(was, sizeof was) != 0);
        umask(022);
        for (int own = 0; own < 2; own++) {
            chdir("/");
            fs_own = own;
            r1 = clone(fs_thread, st2 + sizeof st2, CLONE_VM | CLONE_FS | SIGCHLD, 0);
            check("clone with CLONE_FS", r1 > 0 && waitpid(r1, &s2, 0) == r1 && s2 == 0);
            check(own ? "unshared: its chdir not ours" : "shared: its chdir ours",
                  getcwd(w, sizeof w) && strcmp(w, own ? "/" : "/proc") == 0);
            check(own ? "unshared: its umask not ours" : "shared: its umask ours", umask(022) == (own ? 022 : 027));
        }
        chdir("/");
        r1 = clone(fs_thread, st2 + sizeof st2, CLONE_VM | SIGCHLD, 0);
        check("without CLONE_FS: not ours", r1 > 0 && waitpid(r1, &s2, 0) == r1 && getcwd(w, sizeof w) &&
              strcmp(w, "/") == 0);
        chdir(was);
    }

    /* unshare */
    check("unshare files", unshare(CLONE_FILES | CLONE_FS) == 0);
    /* (namespaces: nstest) */

    if (!bad)
        printf("pidtest: ok\n");
    return bad;
}
