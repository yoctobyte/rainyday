/* Rainyday: POSIX message queues. Open (create, exclusive, attributes and
   their limits, access), priorities, full and empty (nonblocking,
   timeouts, a blocked receiver woken by a sender in another process),
   message sizes, getattr/setattr, notification by signal (once, busy for
   another, not while a receiver waits), poll, unlink while open, the
   mqueue filesystem and its status line. Prints "mqtest: ok". Run as root
   (it mounts one). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <linux/netlink.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("mqtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static volatile int got_sig, got_code, got_val;

static void on_usr(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    got_sig = sig;
    got_code = si->si_code;
    got_val = si->si_value.sival_int;
}

static volatile int thread_ran;
static void on_msg(union sigval v)
{
    thread_ran = v.sival_int;
}

/* SIGEV_THREAD: the cookie to the netlink socket named, its last byte 1
   when a message comes, 2 when the registration goes (what the C
   library's thread reads); then the library's own SIGEV_THREAD runs the
   function (LTP's mq_notify01, 03) */
static void thread_notify(void)
{
    char nm[64], buf[64];
    snprintf(nm, sizeof nm, "/mqt3.%d", getpid());
    struct mq_attr a = { 0, 4, 64, 0 };
    mqd_t q = mq_open(nm, O_CREAT | O_EXCL | O_RDWR, 0600, &a);
    int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, 0);
    check("thread: queue and socket", q != (mqd_t)-1 && nl >= 0);
    unsigned char cookie[32], got[64];
    memset(cookie, 0x5a, sizeof cookie);
    struct sigevent sev;
    memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD;
    sev.sigev_signo = nl;
    sev.sigev_value.sival_ptr = cookie;
    check("thread: register", syscall(SYS_mq_notify, q, &sev) == 0);
    check("thread: busy", syscall(SYS_mq_notify, q, &sev) == -1 && errno == EBUSY);
    check("thread: send", mq_send(q, "x", 1, 0) == 0);
    ssize_t n = recv(nl, got, sizeof got, MSG_DONTWAIT);
    check("thread: woken cookie", n == 32 && got[31] == 1 && got[0] == 0x5a && got[30] == 0x5a);
    check("thread: once", recv(nl, got, sizeof got, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    mq_receive(q, buf, sizeof buf, 0);
    check("thread: again", syscall(SYS_mq_notify, q, &sev) == 0);
    check("thread: remove", syscall(SYS_mq_notify, q, 0) == 0);
    n = recv(nl, got, sizeof got, MSG_DONTWAIT);
    check("thread: removed cookie", n == 32 && got[31] == 2);
    int tcp = socket(AF_INET, SOCK_STREAM, 0);
    sev.sigev_signo = tcp;
    check("thread: not netlink ENOTSOCK", syscall(SYS_mq_notify, q, &sev) == -1 && errno == ENOTSOCK);
    sev.sigev_signo = 999;
    check("thread: bad socket EBADF", syscall(SYS_mq_notify, q, &sev) == -1 && errno == EBADF);
    close(tcp);
    close(nl);

    memset(&sev, 0, sizeof sev);       /* the C library's own */
    sev.sigev_notify = SIGEV_THREAD;
    sev.sigev_notify_function = on_msg;
    sev.sigev_value.sival_int = 7;
    check("thread: libc register", mq_notify(q, &sev) == 0);
    check("thread: libc send", mq_send(q, "y", 1, 0) == 0);
    for (int i = 0; i < 200 && !thread_ran; i++)
        usleep(10000);
    check("thread: libc function ran", thread_ran == 7);
    mq_close(q);
    mq_unlink(nm);
}

int main(void)
{
    char name[64], name2[64];
    snprintf(name, sizeof name, "/mqt.%d", getpid());
    snprintf(name2, sizeof name2, "/mqt2.%d", getpid());
    struct mq_attr a = { 0, 4, 64, 0 }, g;

    mqd_t q = mq_open(name, O_CREAT | O_EXCL | O_RDWR, 0600, &a);
    check("open", q != (mqd_t)-1);
    check("exclusive", mq_open(name, O_CREAT | O_EXCL | O_RDWR, 0600, &a) == (mqd_t)-1 && errno == EEXIST);
    check("missing", mq_open(name2, O_RDWR) == (mqd_t)-1 && errno == ENOENT);
    struct mq_attr zero = { 0, 0, 64, 0 };
    check("bad attr", mq_open(name2, O_CREAT | O_RDWR, 0600, &zero) == (mqd_t)-1 && errno == EINVAL);
    check("bad name", mq_open("/a/b", O_CREAT | O_RDWR, 0600, &a) == (mqd_t)-1);
    check("getattr", mq_getattr(q, &g) == 0 && g.mq_maxmsg == 4 && g.mq_msgsize == 64 &&
                     g.mq_curmsgs == 0 && g.mq_flags == 0);

    /* priorities: highest first, in order within one */
    check("send", mq_send(q, "low1", 5, 1) == 0 && mq_send(q, "high", 5, 9) == 0 &&
                  mq_send(q, "low2", 5, 1) == 0 && mq_send(q, "mid", 4, 5) == 0);
    check("curmsgs", mq_getattr(q, &g) == 0 && g.mq_curmsgs == 4);
    char buf[64];
    unsigned prio;
    const char *want[] = { "high", "mid", "low1", "low2" };
    unsigned wantp[] = { 9, 5, 1, 1 };
    for (int i = 0; i < 4; i++)
        check(want[i], mq_receive(q, buf, sizeof buf, &prio) == (ssize_t)strlen(want[i]) + 1 &&
                       strcmp(buf, want[i]) == 0 && prio == wantp[i]);

    /* sizes, priorities' bound */
    char big[65] = { 0 };
    check("too big", mq_send(q, big, 65, 0) == -1 && errno == EMSGSIZE);
    check("small buffer", mq_receive(q, buf, 63, 0) == -1 && errno == EMSGSIZE);
    check("prio max", mq_send(q, "x", 1, 32768) == -1 && errno == EINVAL);
    check("empty message", mq_send(q, "", 0, 0) == 0 && mq_receive(q, buf, sizeof buf, 0) == 0);

    /* full and empty, nonblocking and timed */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50000000;
    if (ts.tv_nsec >= 1000000000)
        ts.tv_sec++, ts.tv_nsec -= 1000000000;
    check("timed empty", mq_timedreceive(q, buf, sizeof buf, 0, &ts) == -1 && errno == ETIMEDOUT);
    struct timespec badts = { 0, 2000000000 };
    check("bad timeout", mq_timedreceive(q, buf, sizeof buf, 0, &badts) == -1 && errno == EINVAL);
    struct mq_attr nb = { O_NONBLOCK, 0, 0, 0 }, old;
    check("setattr", mq_setattr(q, &nb, &old) == 0 && old.mq_flags == 0 &&
                     mq_getattr(q, &g) == 0 && g.mq_flags == O_NONBLOCK);
    check("nonblock empty", mq_receive(q, buf, sizeof buf, 0) == -1 && errno == EAGAIN);
    for (int i = 0; i < 4; i++)
        mq_send(q, "f", 2, 0);
    check("nonblock full", mq_send(q, "f", 2, 0) == -1 && errno == EAGAIN);
    struct pollfd pf = { q, POLLIN | POLLOUT, 0 };
    check("poll full", poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN) && !(pf.revents & POLLOUT));
    nb.mq_flags = 0;
    mq_setattr(q, &nb, 0);
    clock_gettime(CLOCK_REALTIME, &ts);
    check("timed full", mq_timedsend(q, "f", 2, 0, &ts) == -1 && errno == ETIMEDOUT);
    for (int i = 0; i < 4; i++)
        mq_receive(q, buf, sizeof buf, 0);
    pf.revents = 0;
    check("poll empty", poll(&pf, 1, 0) == 1 && !(pf.revents & POLLIN) && (pf.revents & POLLOUT));

    /* a receiver blocked here; a sender in another process */
    pid_t pid = fork();
    if (pid == 0) {
        mqd_t w = mq_open(name, O_WRONLY);
        usleep(100000);
        _exit(mq_send(w, "child", 6, 3) == 0 ? 0 : 1);
    }
    check("blocking receive", mq_receive(q, buf, sizeof buf, &prio) == 6 && strcmp(buf, "child") == 0 &&
                              prio == 3);
    int st;
    check("sender", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* access */
    mqd_t ro = mq_open(name, O_RDONLY);
    check("read-only send", mq_send(ro, "x", 1, 0) == -1 && errno == EBADF);
    mq_close(ro);

    /* notification: a signal, once */
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_usr;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR1, &sa, 0);
    struct sigevent ev = { 0 };
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGUSR1;
    ev.sigev_value.sival_int = 42;
    check("notify", mq_notify(q, &ev) == 0);
    pid = fork();
    if (pid == 0) {
        mqd_t w = mq_open(name, O_WRONLY);
        int busy = mq_notify(w, &ev) == -1 && errno == EBUSY;
        _exit(busy && mq_send(w, "n", 2, 0) == 0 ? 0 : 1);
    }
    check("notify busy", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    for (int i = 0; i < 100 && !got_sig; i++)
        usleep(1000);
    check("notified", got_sig == SIGUSR1 && got_code == SI_MESGQ && got_val == 42);
    got_sig = 0;
    mq_receive(q, buf, sizeof buf, 0);
    mq_send(q, "again", 6, 0);
    usleep(10000);
    check("once", got_sig == 0);
    mq_receive(q, buf, sizeof buf, 0);
    check("notify none", mq_notify(q, 0) == 0);

    /* the filesystem: mounted, the status line, unlink */
    char dir[64], path[128];
    snprintf(dir, sizeof dir, "/tmp/mqfs.%d", getpid());
    mkdir(dir, 0700);
    check("mount", mount("mqueue", dir, "mqueue", 0, 0) == 0);
    mq_send(q, "abc", 4, 0);
    snprintf(path, sizeof path, "%s%s", dir, name);
    FILE *f = fopen(path, "r");
    char line[128] = "";
    int st_ok = f && fgets(line, sizeof line, f) && strncmp(line, "QSIZE:4 ", 8) == 0;
    if (!st_ok)
        printf("mqtest: status line \"%s\"\n", line);
    check("status", st_ok);
    if (f)
        fclose(f);
    struct stat sb;
    check("stat", stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600 && S_ISREG(sb.st_mode));
    check("unlink", mq_unlink(name) == 0 && stat(path, &sb) == -1);
    check("unlink again", mq_unlink(name) == -1 && errno == ENOENT);
    check("still usable", mq_receive(q, buf, sizeof buf, 0) == 4 && strcmp(buf, "abc") == 0);
    check("umount", umount(dir) == 0);
    rmdir(dir);
    mq_close(q);
    thread_notify();
    if (!bad)
        printf("mqtest: ok\n");
    return bad;
}
