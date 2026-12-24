/* Rainyday: pid namespaces, as root. clone(CLONE_NEWPID): the child is pid 1
   with no parent it can see (getppid 0), its child is 2 with parent 1;
   signals its init has no handler for are ignored from inside (unless it
   blocks them: they wait, for sigtimedwait), SIGKILL
   too; an orphan goes to the namespace's init; waitid and siginfo give
   pids as the namespace numbers them; a fresh /proc shows only the
   namespace's processes, /proc/self and NSpid as it sees them, NSpid from
   outside both numbers. unshare(CLONE_NEWPID) changes pid_for_children,
   not the caller; setns into it; NS_GET_PARENT; from outside SIGKILL
   kills the init, and with it everything in the namespace, after which no
   process may join it (ENOMEM). A PI futex holds the namespace's tid. Prints "pidnstest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

#define NS_GET_PARENT_ 0xb702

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
        printf("pidnstest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* the numbers on a /proc/PID/status line ("NSpid:\t5\t1"): how many */
static int status_ids(const char *file, const char *key, int *ids, int max)
{
    FILE *f = fopen(file, "r");
    if (!f)
        return -1;
    char l[256];
    int n = 0;
    size_t k = strlen(key);
    while (fgets(l, sizeof l, f))
        if (strncmp(l, key, k) == 0 && l[k] == ':') {
            char *p = l + k + 1;
            while (n < max) {
                char *e;
                long v = strtol(p, &e, 10);
                if (e == p)
                    break;
                ids[n++] = (int)v;
                p = e;
            }
        }
    fclose(f);
    return n;
}

static int count_pids_in_proc(void)
{
    DIR *d = opendir("/proc");
    if (!d)
        return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (e->d_name[0] >= '1' && e->d_name[0] <= '9')
            n++;
    closedir(d);
    return n;
}

/* inside the new namespace, as its init */
static int as_init(void)
{
    check("init pid", getpid() == 1);
    check("init ppid", getppid() == 0);
    check("init setsid", setsid() == 1 && getsid(0) == 1 && getpgrp() == 1);
    /* a PI futex holds the owner's tid as the namespace numbers it */
    static uint32_t pi;
    check("lock_pi", syscall(SYS_futex, &pi, FUTEX_LOCK_PI_PRIVATE, 0, 0, 0, 0) == 0 && pi == 1);
    check("unlock_pi", syscall(SYS_futex, &pi, FUTEX_UNLOCK_PI_PRIVATE, 0, 0, 0, 0) == 0 && pi == 0);
    signal(SIGTERM, SIG_DFL);
    pid_t c = fork();
    if (c == 0) {
        int ok = getpid() == 2 && getppid() == 1;
        /* no handler in init: ignored from inside, SIGKILL as well */
        ok = ok && kill(1, SIGTERM) == 0 && kill(1, SIGKILL) == 0;
        _exit(ok ? 0 : 1);
    }
    check("child pid", c == 2);
    siginfo_t si;
    memset(&si, 0, sizeof si);
    check("waitid", waitid(P_PID, 2, &si, WEXITED) == 0 && si.si_pid == 2 && si.si_status == 0);
    /* but a signal init blocks waits for it (busybox init takes SIGUSR2,
       poweroff, with sigtimedwait, and has no handler) */
    sigset_t usr2, old;
    sigemptyset(&usr2);
    sigaddset(&usr2, SIGUSR2);
    sigprocmask(SIG_BLOCK, &usr2, &old);
    c = fork();
    if (c == 0)
        _exit(kill(1, SIGUSR2) == 0 ? 0 : 1);
    waitpid(c, 0, 0);
    struct timespec soon = { 1, 0 };
    memset(&si, 0, sizeof si);
    check("blocked signal kept for init", sigtimedwait(&usr2, &si, &soon) == SIGUSR2 && si.si_pid == c);
    sigprocmask(SIG_SETMASK, &old, 0);
    /* an orphan: its parent goes, it is init's */
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t a = fork();
    if (a == 0) {
        pid_t b = fork();
        if (b == 0) {
            close(p[0]);
            for (int i = 0; i < 200 && getppid() != 1; i++)
                usleep(5000);
            _exit(getppid() == 1 ? 0 : 1);
        }
        _exit(0);
    }
    close(p[1]);
    int st;
    check("a reaped", waitpid(a, &st, 0) == a && WIFEXITED(st));
    pid_t got = wait(&st);
    check("orphan reaped by init", got > 2 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    close(p[0]);
    /* its own /proc */
    check("mount ns", unshare(CLONE_NEWNS) == 0 && mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) == 0);
    check("mount proc", mount("proc", "/proc", "proc", 0, 0) == 0);
    char self[16] = "";
    check("proc self", readlink("/proc/self", self, sizeof self - 1) > 0 && strcmp(self, "1") == 0);
    check("proc lists only it", count_pids_in_proc() == 1);
    int ids[4];
    check("NSpid inside", status_ids("/proc/1/status", "NSpid", ids, 4) == 1 && ids[0] == 1);
    check("proc 1 stat", access("/proc/1/stat", R_OK) == 0);
    return bad;
}

/* systemd's (sd-pidns-child): the namespace's init forks a helper, opens
   a pidfd on it by the pid it sees, unshares a user namespace and waits
   for it by the pidfd (a pidfd named the global pid of that number:
   ECHILD, "Failed to set up user namespacing") */
static int pidfd_in_ns(void)
{
    pid_t h = fork();
    if (h == 0) {
        usleep(100000);
        _exit(7);
    }
    if (h != 2)
        return 1;
    int fd = (int)syscall(SYS_pidfd_open, h, 0);
    if (fd < 0)
        return 2;
    if (unshare(CLONE_NEWUSER) < 0)
        return 3;
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid((idtype_t)3 /* P_PIDFD */, (id_t)fd, &si, WEXITED) < 0)
        return 4;
    if (si.si_pid != h || si.si_status != 7)
        return 5;
    return 0;
}

int main(void)
{
    if (geteuid() != 0) {
        printf("pidnstest: ok (not root: nothing to try)\n");
        return 0;
    }
    setvbuf(stdout, 0, _IONBF, 0);
    /* clone(CLONE_NEWPID) */
    pid_t c = (pid_t)CLONE_RAW(CLONE_NEWPID | SIGCHLD, 0);
    if (c == 0)
        _exit(as_init());
    check("clone", c > 0);
    int st;
    check("init ok", waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    c = (pid_t)CLONE_RAW(CLONE_NEWPID | SIGCHLD, 0);
    if (c == 0)
        _exit(pidfd_in_ns());
    check("a pidfd opened inside, waited for", c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* unshare: for the children only */
    struct stat own, kids;
    char l1[64] = "", l2[64] = "";
    check("own ns", stat("/proc/self/ns/pid", &own) == 0);
    check("unshare", unshare(CLONE_NEWPID) == 0);
    check("no init yet", stat("/proc/self/ns/pid_for_children", &kids) == -1 && errno == ENOENT &&
                         readlink("/proc/self/ns/pid_for_children", l2, sizeof l2 - 1) == -1 &&
                         errno == ENOENT);
    check("unshare twice", unshare(CLONE_NEWPID) == -1 && errno == EINVAL);
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t init = fork();
    if (init == 0) {
        pid_t sleeper = fork();
        if (sleeper == 0) {
            close(p[0]);
            for (;;)
                pause();
        }
        close(p[1]);
        for (;;)
            pause();
    }
    close(p[1]);
    usleep(100000);
    check("caller stays", readlink("/proc/self/ns/pid", l1, sizeof l1 - 1) > 0 &&
                          readlink("/proc/self/ns/pid_for_children", l2, sizeof l2 - 1) > 0 &&
                          strcmp(l1, l2) != 0 && getpid() > 1);
    char path[64];
    int ids[4];
    snprintf(path, sizeof path, "/proc/%d/status", init);
    check("NSpid outside", status_ids(path, "NSpid", ids, 4) == 2 && ids[0] == init && ids[1] == 1);
    /* the namespace's file: its parent is the caller's */
    snprintf(path, sizeof path, "/proc/%d/ns/pid", init);
    int nfd = open(path, O_RDONLY);
    check("ns file", nfd >= 0);
    int up = ioctl(nfd, NS_GET_PARENT_, 0);
    struct stat ust;
    check("NS_GET_PARENT", up >= 0 && fstat(up, &ust) == 0 && ust.st_ino == own.st_ino);
    close(up);
    check("setns", setns(nfd, CLONE_NEWPID) == 0);
    pid_t third = fork();
    if (third == 0)
        _exit(getpid() == 3 && getppid() == 0 ? 0 : 1);
    check("third", third > 0 && waitpid(third, &st, 0) == third && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* from outside, SIGKILL kills init, and the namespace with it */
    check("kill init", kill(init, SIGKILL) == 0 && waitpid(init, &st, 0) == init && WIFSIGNALED(st) &&
                       WTERMSIG(st) == SIGKILL);
    char ch;
    check("all gone", read(p[0], &ch, 1) == 0);
    errno = 0;
    pid_t late = fork();
    if (late == 0)
        _exit(0);
    check("no joining a dead namespace", late == -1 && errno == ENOMEM);
    if (late > 0)
        waitpid(late, &st, 0);
    if (!bad)
        printf("pidnstest: ok\n");
    return bad;
}
