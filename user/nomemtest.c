/* Rainyday: the system calls while the kernel finds no memory now and then
   (ticket 0015). On a kernel booted with selftest.probe=1 one kernel
   allocation in N fails (/proc/sys/debug/probe), and children do ordinary
   things, a hundred kinds of call, each allowed to fail and none to do
   wrong: no panic, no hang, no fault in a child, what was read is what was
   written. After each kind it is done once more with memory, and must work.
   At the end the kernel holds no more small blocks than a run without
   failures leaves. ROUNDS (3), ONLY=name. Elsewhere (Linux) without the
   failures. Root.

   Copyright (c) 2026 René Tegel. SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>

static int bad;

static int fail_one_in(int n)
{
    static int fd = -2;
    char v[32];
    int k = snprintf(v, sizeof v, "kmalloc %d", n), r = -1;
    if (fd == -2)
        fd = open("/proc/sys/debug/probe", O_WRONLY | O_CLOEXEC);
    for (int i = 0; fd >= 0 && i < 1000 && r < 0; i++)
        r = pwrite(fd, v, (size_t)k, 0) == k ? 0 : -1;
    return r;
}

/* Each kind returns 0, or the line of what did not work. What did work must
   be right: WRONG ends the child with 99. */
#define TRY(c) do { if (!(c)) return __LINE__; } while (0)
#define WRONG(c) do { if (c) { dprintf(1, "nomemtest: FAIL line %d: %s (errno %d)\n", __LINE__, #c, errno); _exit(99); } } while (0)

static int k_files(void)
{
    char d[64], a[80], b[80], buf[9000], c[9000];
    snprintf(d, sizeof d, "/tmp/nomem.%d", getpid());
    snprintf(a, sizeof a, "%s/a", d);
    snprintf(b, sizeof b, "%s/b", d);
    memset(buf, 'x', sizeof buf);
    int bad_line = 0, fd = -1;
    if (mkdir(d, 0755))
        return __LINE__;
    if ((fd = open(a, O_RDWR | O_CREAT | O_EXCL, 0644)) < 0)
        bad_line = __LINE__;
    else {
        ssize_t w = write(fd, buf, sizeof buf);
        if (w != sizeof buf)
            bad_line = __LINE__;
        if (w > 0) {
            ssize_t r = pread(fd, c, sizeof c, 0);
            WRONG(r > w || (r > 0 && memcmp(buf, c, (size_t)r)));
            if (r != w)
                bad_line = __LINE__;
        }
        if (ftruncate(fd, 100000) || fsync(fd) || fallocate(fd, 0, 0, 50000))
            bad_line = __LINE__;
        if (fsetxattr(fd, "user.x", "value", 5, 0) && errno != EOPNOTSUPP)
            bad_line = __LINE__;
        close(fd);
    }
    struct stat st;
    if (link(a, b) || symlink("a", "/tmp/nomem-l") || rename(b, a) || stat(a, &st))
        bad_line = bad_line ? bad_line : __LINE__;
    unlink("/tmp/nomem-l");
    DIR *dir = opendir(d);
    if (dir) {
        while (readdir(dir))
            ;
        closedir(dir);
    }
    for (int i = 0; i < 50; i++) {      /* (cleaned up whatever fails) */
        unlink(a), unlink(b);
        if (rmdir(d) == 0 || errno == ENOENT)
            return bad_line;
    }
    return __LINE__;
}

static int k_pipes(void)
{
    int p[2], q[2];
    char b[70000], c[70000];
    TRY(pipe(p) == 0);
    TRY(pipe2(q, O_NONBLOCK) == 0);
    memset(b, 'p', sizeof b);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    ssize_t w = write(p[1], b, 50000);
    TRY(w > 0);
    ssize_t t = tee(p[0], q[1], 5000, SPLICE_F_NONBLOCK), r = 0, k;
    while ((k = read(p[0], c, sizeof c)) > 0) {
        WRONG(memcmp(b, c, (size_t)k));
        r += k;
    }
    WRONG(r > w);
    TRY(r == w && t > 0);
    TRY(fcntl(p[1], F_SETPIPE_SZ, 1 << 15) > 0);
    return 0;
}

static int k_unix(void)
{
    int s[2], f = open("/dev/null", O_RDWR);
    TRY(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, s) == 0);
    char b[4] = "abc", cb[CMSG_SPACE(sizeof(int))] = { 0 };
    struct iovec v = { b, 4 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = cb, .msg_controllen = sizeof cb };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &f, sizeof f);
    TRY(sendmsg(s[0], &m, 0) == 4);
    memset(b, 0, 4);
    TRY(recvmsg(s[1], &m, 0) == 4);
    WRONG(memcmp(b, "abc", 4));
    int d[2];
    TRY(socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0, d) == 0);
    TRY(send(d[0], "datagram", 8, 0) == 8);
    char g[16];
    ssize_t n = recv(d[1], g, sizeof g, 0);
    WRONG(n > 0 && (n != 8 || memcmp(g, "datagram", 8)));
    TRY(n == 8);
    int l = socket(AF_UNIX, SOCK_STREAM, 0), c = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    socklen_t al = (socklen_t)(sizeof(sa_family_t) + 1 + (size_t)snprintf(a.sun_path + 1, 50, "nomem%d", getpid()));
    TRY(l >= 0 && c >= 0 && bind(l, (void *)&a, al) == 0 && listen(l, 4) == 0);
    TRY(connect(c, (void *)&a, al) == 0);
    TRY(accept4(l, 0, 0, SOCK_NONBLOCK) >= 0);
    return 0;
}

static int k_inet(void)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t k = sizeof a;
    char b[4000], c[4000];
    memset(b, 'u', sizeof b);
    int u = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    TRY(u >= 0 && bind(u, (void *)&a, k) == 0 && getsockname(u, (void *)&a, &k) == 0);
    TRY(sendto(u, b, sizeof b, 0, (void *)&a, k) == sizeof b);
    ssize_t n = recv(u, c, sizeof c, 0);
    WRONG(n > 0 && (n != sizeof b || memcmp(b, c, sizeof b)));
    TRY(n > 0);
    int l = socket(AF_INET, SOCK_STREAM, 0), s = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval tv = { 0, 300000 };
    a.sin_port = 0;
    TRY(l >= 0 && s >= 0 && bind(l, (void *)&a, k) == 0 && listen(l, 4) == 0 && getsockname(l, (void *)&a, &k) == 0);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(l, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    TRY(connect(s, (void *)&a, k) == 0);
    int f = accept(l, 0, 0);
    TRY(f >= 0);
    TRY(write(s, b, sizeof b) == sizeof b);
    setsockopt(f, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    n = recv(f, c, sizeof c, MSG_WAITALL);
    WRONG(n > 0 && memcmp(b, c, (size_t)n));
    TRY(n == sizeof b);
    return 0;
}

static int k_events(void)
{
    int e = epoll_create1(0), v = eventfd(1, EFD_NONBLOCK), t = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, &s, 0);
    int g = signalfd(-1, &s, SFD_NONBLOCK), i = inotify_init1(IN_NONBLOCK);
    TRY(e >= 0 && v >= 0 && t >= 0 && g >= 0 && i >= 0);
    int fds[4] = { v, t, g, i };
    for (int k = 0; k < 4; k++) {
        struct epoll_event ev = { .events = EPOLLIN, .data.fd = fds[k] };
        TRY(epoll_ctl(e, EPOLL_CTL_ADD, fds[k], &ev) == 0);
    }
    struct itimerspec it = { .it_value.tv_nsec = 1000000 };
    TRY(timerfd_settime(t, 0, &it, 0) == 0);
    TRY(kill(getpid(), SIGUSR1) == 0);
    TRY(inotify_add_watch(i, "/tmp", IN_CREATE) >= 0);
    struct epoll_event out[8];
    int n = epoll_wait(e, out, 8, 50);
    TRY(n >= 1);
    struct pollfd p[4] = { { v, POLLIN, 0 }, { t, POLLIN, 0 }, { g, POLLIN, 0 }, { i, POLLIN, 0 } };
    TRY(poll(p, 4, 10) >= 1);
    timer_t tm;
    struct sigevent sev = { .sigev_notify = SIGEV_NONE };
    TRY(timer_create(CLOCK_MONOTONIC, &sev, &tm) == 0);
    timer_delete(tm);
    return 0;
}

static int k_memory(void)
{
    size_t n = 1 << 20;
    char *p = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TRY(p != MAP_FAILED);
    for (size_t i = 0; i < n; i += 4096)
        p[i] = (char)(i >> 12);
    int r = 0;
    char *q = mremap(p, n, 2 * n, MREMAP_MAYMOVE);
    if (q != MAP_FAILED)
        p = q, n *= 2;
    else
        r = __LINE__;
    for (size_t i = 0; i < 1 << 20; i += 4096)
        WRONG(p[i] != (char)(i >> 12));
    for (size_t i = 0; i + 8192 <= n; i += 32768)       /* (cut into many regions) */
        if (mprotect(p + i, 4096, PROT_READ))
            r = __LINE__;
    if (madvise(p, 65536, MADV_DONTNEED))
        r = __LINE__;
    if (munmap(p + 8192, 8192) || munmap(p, n))
        r = __LINE__;
    int m = memfd_create("nomem", 0);
    TRY(m >= 0 && ftruncate(m, 65536) == 0);
    p = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
    TRY(p != MAP_FAILED);
    /* (a page fault without memory: SIGBUS or SIGKILL: Linux's too. Not here: by write) */
    TRY(pwrite(m, "shared", 6, 4096) == 6);
    WRONG(memcmp(p + 4096, "shared", 6));
    return r;
}

static void *thread(void *a) { *(int *)a = 7; return a; }

static int k_processes(void)
{
    int st;
    volatile int line = 0;              /* (vfork) */
    pid_t p = fork();
    if (p == 0)
        _exit(5);
    if (p < 0)
        line = __LINE__;
    else
        WRONG(waitpid(p, &st, 0) != p || (st != 5 << 8 && !WIFSIGNALED(st)));
    p = vfork();
    if (p == 0) {
        execl("/proc/self/exe", "nomemtest", "--exit", (char *)0);
        _exit(6);
    }
    if (p < 0)
        line = __LINE__;
    else {
        WRONG(waitpid(p, &st, 0) != p);
        if (st != 3 << 8)
            line = __LINE__;
        WRONG(WIFEXITED(st) && WEXITSTATUS(st) != 3 && WEXITSTATUS(st) != 6 && WEXITSTATUS(st) != 127);
    }
    pthread_t t;
    int v = 0;
    if (pthread_create(&t, 0, thread, &v) == 0) {
        pthread_join(t, 0);
        WRONG(v != 7);
    } else
        line = __LINE__;
    long ns = SIGCHLD | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWPID;
#ifdef __s390x__                        /* (the stack first there) */
    p = (pid_t)syscall(SYS_clone, 0L, ns, 0L, 0L, 0L);
#else
    p = (pid_t)syscall(SYS_clone, ns, 0L, 0L, 0L, 0L);
#endif
    if (p == 0)
        _exit(4);
    if (p < 0)
        line = __LINE__;
    else
        WRONG(waitpid(p, &st, 0) != p);
    return line;
}

static int k_ipc(void)
{
    int line = 0, q = msgget(IPC_PRIVATE, 0600), s = semget(IPC_PRIVATE, 3, 0600), m = shmget(IPC_PRIVATE, 20000, 0600);
    struct { long t; char b[600]; } a = { 1, "message" }, b;
    if (q < 0 || msgsnd(q, &a, sizeof a.b, IPC_NOWAIT))
        line = __LINE__;
    else {
        ssize_t n = msgrcv(q, &b, sizeof b.b, 0, IPC_NOWAIT);
        WRONG(n > 0 && (n != sizeof a.b || memcmp(a.b, b.b, sizeof a.b)));
        if (n < 0)
            line = __LINE__;
    }
    struct sembuf op[2] = { { 0, 1, SEM_UNDO }, { 1, 2, 0 } };
    if (s < 0 || semop(s, op, 2))
        line = __LINE__;
    void *p = m < 0 ? (void *)-1 : shmat(m, 0, 0);
    if (p == (void *)-1)
        line = __LINE__;
    else
        shmdt(p);
    if (q >= 0) WRONG(msgctl(q, IPC_RMID, 0) && errno != ENOMEM);
    if (s >= 0) WRONG(semctl(s, 0, IPC_RMID) && errno != ENOMEM);
    if (m >= 0) WRONG(shmctl(m, IPC_RMID, 0) && errno != ENOMEM);
    char n[32];
    snprintf(n, sizeof n, "/nomem%d", getpid());
    struct mq_attr at = { .mq_maxmsg = 4, .mq_msgsize = 100 };
    mqd_t mq = mq_open(n, O_RDWR | O_CREAT | O_NONBLOCK, 0600, &at);
    if (mq == (mqd_t)-1)
        return errno == ENOSYS ? line : __LINE__;
    char x[100];
    if (mq_send(mq, "queued", 6, 1))
        line = __LINE__;
    else if (mq_receive(mq, x, sizeof x, 0) != 6)
        line = __LINE__;
    for (int i = 0; i < 50 && mq_unlink(n) && errno == ENOMEM; i++)
        ;
    return line;
}

static int k_proc(void)
{
    static const char *const f[] = {
        "/proc/self/maps", "/proc/self/smaps", "/proc/self/status", "/proc/self/stat", "/proc/self/mountinfo", "/proc/self/cmdline",
        "/proc/self/environ", "/proc/self/limits", "/proc/meminfo", "/proc/stat", "/proc/cpuinfo", "/proc/interrupts", "/proc/net/tcp",
        "/proc/net/dev", "/proc/net/route", "/proc/net/unix", "/proc/mounts", "/proc/filesystems", "/proc/uptime", "/proc/version",
        "/proc/self/fdinfo/0", "/proc/devices", "/proc/partitions", "/proc/vmstat", "/proc/slabinfo", "/proc/self/auxv",
    };
    static char b[1 << 16];
    int line = 0;
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) {
        int fd = open(f[i], O_RDONLY);
        if (fd < 0) {
            line = errno == ENOENT ? line : __LINE__;
            continue;
        }
        ssize_t n;
        while ((n = read(fd, b, sizeof b)) > 0)
            ;
        if (n < 0)
            line = __LINE__;
        close(fd);
    }
    static const char *const d[] = { "/proc", "/proc/self/fd", "/proc/self/task", "/sys", "/sys/class", "/dev" };
    for (size_t i = 0; i < sizeof d / sizeof *d; i++) {
        DIR *p = opendir(d[i]);
        if (!p) {
            line = errno == ENOENT ? line : __LINE__;
            continue;
        }
        while (readdir(p))
            ;
        closedir(p);
    }
    return line;
}

static int k_mounts(void)
{
    char d[64];
    int line = 0;
    snprintf(d, sizeof d, "/tmp/nomem-m%d", getpid());
    TRY(unshare(CLONE_NEWNS) == 0);
    TRY(mkdir(d, 0755) == 0);
    if (mount("none", d, "tmpfs", 0, "size=1m") == 0) {
        char f[80];
        snprintf(f, sizeof f, "%s/f", d);
        int fd = open(f, O_RDWR | O_CREAT, 0600);
        if (fd < 0 || write(fd, d, sizeof d) != sizeof d)
            line = __LINE__;
        close(fd);
        if (mount(d, d, 0, MS_BIND, 0))
            line = __LINE__;
        for (int i = 0; i < 100 && (umount2(d, 0) == 0 || errno == ENOMEM); i++)
            ;
    } else
        line = __LINE__;
    for (int i = 0; i < 50 && rmdir(d) && errno == ENOMEM; i++)
        ;
    return line;
}

static int k_misc(void)
{
    int line = 0, t = open("/dev/ptmx", O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (t < 0)
        line = errno == ENOENT ? 0 : __LINE__;
    else {
        int z = 0, n = 0;
        if (ioctl(t, TIOCSPTLCK, &z) == 0 && ioctl(t, TIOCGPTN, &n) == 0) {
            char s[32], b[32];
            snprintf(s, sizeof s, "/dev/pts/%d", n);
            int fd = open(s, O_RDWR | O_NOCTTY);
            if (fd < 0 || write(fd, "tty", 3) != 3)
                line = __LINE__;
            ssize_t r = read(t, b, sizeof b);
            WRONG(r > 0 && memcmp(b, "tty", (size_t)(r < 3 ? r : 3)));
            close(fd);
        }
        close(t);
    }
    struct flock fl = { .l_type = F_WRLCK, .l_start = 5, .l_len = 9 };
    int f = open("/tmp/nomem-lock", O_RDWR | O_CREAT, 0600);
    if (f < 0 || fcntl(f, F_SETLK, &fl) || flock(f, LOCK_EX | LOCK_NB))
        line = __LINE__;
    fl.l_type = F_UNLCK, fl.l_start = 7, fl.l_len = 2;
    if (f >= 0 && fcntl(f, F_SETLK, &fl))
        line = __LINE__;
    int fds[60], n = 0;
    while (n < 60 && (fds[n] = dup(0)) >= 0)
        n++;
    while (n)
        close(fds[--n]);
    char *big[200];
    for (int i = 0; i < 199; i++)
        big[i] = (char *)"an argument of some length, so that there is something to copy";
    big[199] = 0;
    pid_t p = fork();
    if (p == 0) {
        prctl(PR_SET_NAME, "nomem-exec");
        char *env[] = { 0 };
        big[1] = (char *)"--exit";
        execve("/proc/self/exe", big, env);
        _exit(6);
    }
    int st;
    if (p > 0)
        WRONG(waitpid(p, &st, 0) != p);
    return p < 0 ? __LINE__ : line;
}

static const struct kind {
    const char *name;
    int (*f)(void);
} kinds[] = {
    { "files", k_files }, { "pipes", k_pipes }, { "unix", k_unix }, { "inet", k_inet }, { "events", k_events }, { "memory", k_memory },
    { "processes", k_processes }, { "ipc", k_ipc }, { "proc", k_proc }, { "mounts", k_mounts }, { "misc", k_misc },
};
#define PLAIN 40                        /* runs without failures: what is kept (a cache) is kept by the first few */
#define NKIND (sizeof kinds / sizeof *kinds)

/* kernel blocks in use, or 0: not told */
static long blocks(void)
{
    char l[128];
    long v = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(l, sizeof l, f))
        sscanf(l, "KmallocSmall: %ld", &v);
    if (f)
        fclose(f);
    return v;
}

/* kind k in a child, one allocation in n failing: 0: all of it worked, 1: some call failed, -1: wrong */
static int once(size_t k, int n, int seed)
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        alarm(20);
        for (int i = 0; i < seed % 7; i++)
            close(dup(0));
        if (n)
            fail_one_in(n);
        int r = kinds[k].f();
        if (n)
            fail_one_in(0);
        else if (r)
            printf("nomemtest: (%s: line %d, errno %d)\n", kinds[k].name, r, errno);
        fflush(stdout);
        _exit(r ? 1 : 0);
    }
    int st = -1;
    while (waitpid(p, &st, 0) < 0 && errno != ECHILD)
        ;
    if (n)
        fail_one_in(0);
    if (WIFEXITED(st) && WEXITSTATUS(st) <= 1)
        return WEXITSTATUS(st);
    /* (out of memory in a page fault: killed, as by Linux) */
    if (n && WIFSIGNALED(st) && (WTERMSIG(st) == SIGKILL || WTERMSIG(st) == SIGBUS || WTERMSIG(st) == SIGSEGV))
        return 2;
    printf("nomemtest: FAIL %s, one in %d: ended %#x\n", kinds[k].name, n, st);
    bad = 1;
    return -1;
}

/* the blocks more than before; some go a little later (connections in
   TIME_WAIT: 2 s) */
static long left(long before)
{
    long n = 0;
    for (int i = 0; i < 40; i++) {
        if ((n = blocks() - before) <= 0)
            break;
        struct timespec ts = { 0, 100000000 };
        nanosleep(&ts, 0);
    }
    return n;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--exit"))
        return 3;
    setvbuf(stdout, 0, _IOLBF, 0);
    struct ifreq fr = { .ifr_name = "lo" };
    int ls = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(ls, SIOCGIFFLAGS, &fr) == 0 && !(fr.ifr_flags & IFF_UP)) {
        fr.ifr_flags |= IFF_UP;
        ioctl(ls, SIOCSIFFLAGS, &fr);
    }
    close(ls);
    static const int rates[] = { 2, 3, 5, 9, 17, 33, 65, 129, 400 };
    int can = fail_one_in(0) == 0, rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 3;
    const char *only = getenv("ONLY");
    if (!can)
        printf("nomemtest: (no failures: a Rainyday booted with selftest.probe=1 has them)\n");
    for (size_t k = 0; k < NKIND; k++) {
        if (only && strcmp(only, kinds[k].name))
            continue;
        int n[4] = { 0 };
        if (once(k, 0, 0)) {
            printf("nomemtest: FAIL %s with memory\n", kinds[k].name);
            bad = 1;
            continue;
        }
        for (int i = 0; i < 5; i++)
            once(k, 0, i);
        long before = blocks();
        for (int i = 0; i < PLAIN; i++)
            once(k, 0, i);
        long plain = left(before);
        before = blocks();
        for (int r = 0; can && r < rounds * 9; r++) {
            int v = once(k, rates[r % 9], r);
            n[v < 0 ? 3 : v]++;
        }
        long after = left(before);
        if (once(k, 0, 0)) {
            printf("nomemtest: FAIL %s, with memory again\n", kinds[k].name);
            bad = 1;
        }
        printf("nomemtest: (%s: %d runs whole, %d with calls refused, %d killed; blocks %+ld, without failures %+ld)\n", kinds[k].name,
               n[0], n[1], n[2], after, plain);
        if (before && (plain > PLAIN / 2 || after > (plain > 0 ? plain : 0) + 20)) {
            printf("nomemtest: FAIL %s leaves blocks behind\n", kinds[k].name);
            bad = 1;
        }
    }
    printf("nomemtest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
