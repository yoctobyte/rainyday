/* Rainyday: a bad user pointer is EFAULT, never a kill (ticket 0024).
   The kernel reads and writes user memory only through its copy routines,
   which turn a fault into EFAULT: a buffer that is not mapped, mapped
   read-only (for a result), PROT_NONE, or a kernel address. Each syscall
   family converted so far is called with each kind of bad pointer; the
   process must live and get EFAULT. Also read and write themselves, whose
   data the kernel copies through a buffer of its own in 64 KiB pieces:
   a large read or write still comes out whole where it should, and a
   readv or writev on a datagram socket is one datagram. Prints
   "efaulttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/resource.h>
#include <sys/sem.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <grp.h>
#include <netinet/in.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifdef __mips__
#define NSIG8 16                        /* (128 signals) */
#else
#define NSIG8 8
#endif

static int bad;
static void *ro, *none, *unmapped;
static void *const kernel = (void *)0xffffffff80100000UL;

/* expect r == -1 && errno == EFAULT */
static void want(const char *what, const char *kind, long r)
{
    if (r != -1 || errno != EFAULT) {
        printf("efaulttest: FAIL %s with a %s buffer: %ld (errno %d)\n", what, kind, r, errno);
        bad = 1;
    }
}

/* each kind of bad buffer for a result */
#define OUT(what, call)                                         \
    do {                                                        \
        void *b;                                                \
        b = ro;       want(what, "read-only", (call));          \
        b = none;     want(what, "PROT_NONE", (call));          \
        b = unmapped; want(what, "unmapped", (call));           \
        b = kernel;   want(what, "kernel", (call));             \
    } while (0)

/* each kind of bad buffer for an argument read (read-only is fine there) */
#define IN(what, call)                                          \
    do {                                                        \
        void *b;                                                \
        b = none;     want(what, "PROT_NONE", (call));          \
        b = unmapped; want(what, "unmapped", (call));           \
        b = kernel;   want(what, "kernel", (call));             \
    } while (0)

/* wait4 on a child of its own (Linux reaps it before the EFAULT) */
static long wait_bad(void *b)
{
    pid_t kid = fork();
    if (kid == 0)
        _exit(0);
    usleep(20000);
#ifdef SYS_wait4
    long r = syscall(SYS_wait4, kid, b, 0, 0);
#else                                   /* (riscv32) */
    long r = syscall(SYS_waitid, P_PID, kid, b, WEXITED, 0);
#endif
    int e = errno;
    waitpid(kid, 0, 0);
    errno = e;
    return r;
}

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("efaulttest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* a pipe with a byte in it, read into b */
static long pipe_read_bad(void *b)
{
    int p[2];
    if (pipe(p) < 0 || write(p[1], "x", 1) != 1)
        return -2;
    long r = read(p[0], b, 16);
    int e = errno;
    close(p[0]);
    close(p[1]);
    errno = e;
    return r;
}

#define BIG (1 << 20)

/* read and write: bad buffers, then large counts and datagrams */
static void data_paths(void)
{
    static char data[BIG], back[BIG];
    for (int i = 0; i < BIG; i++)
        data[i] = (char)(i * 7 + (i >> 12));
    char path[64];
    snprintf(path, sizeof path, "/tmp/efault.%d", getpid());
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    check("open a file", fd >= 0);
    unlink(path);
    check("write 1 MiB to a file", write(fd, data, BIG) == BIG);
    check("pread 1 MiB back whole", pread(fd, back, BIG, 0) == BIG && !memcmp(data, back, BIG));
    int zero = open("/dev/zero", O_RDONLY);
    memset(back, 1, BIG);
    check("read 1 MiB of /dev/zero whole", read(zero, back, BIG) == BIG && back[0] == 0 && back[BIG - 1] == 0);

    OUT("read of a file", pread(fd, b, 64, 0));
    OUT("read of /dev/zero", read(zero, b, 64));
    OUT("read of a pipe", pipe_read_bad(b));
    IN("write to a file", pwrite(fd, b, 64, 0));
    struct iovec iv;
    iv.iov_len = 64;
    OUT("readv data", (iv.iov_base = b, readv(zero, &iv, 1)));
    OUT("preadv data", (iv.iov_base = b, preadv(fd, &iv, 1, 0)));
    IN("writev data", (iv.iov_base = b, pwritev(fd, &iv, 1, 0)));
    check("the file is as written", pread(fd, back, BIG, 0) == BIG && !memcmp(data, back, BIG));

    /* a buffer whose second page is PROT_NONE: the first page's worth, or EFAULT */
    long pg = sysconf(_SC_PAGESIZE);
    char *half = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(half + pg, pg, PROT_NONE);
    long r = pread(fd, half, 2 * pg, 0);
    check("read into a half-bad buffer", r == pg || (r == -1 && errno == EFAULT));

    /* a blocking pipe write of 1 MiB is written whole (a reader drains it) */
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t kid = fork();
    if (kid == 0) {
        close(p[1]);
        long got = 0, n;
        while ((n = read(p[0], back, BIG)) > 0)
            got += n;
        _exit(got == BIG ? 0 : 1);
    }
    close(p[0]);
    check("a 1 MiB pipe write, whole", write(p[1], data, BIG) == BIG);
    close(p[1]);
    int st;
    waitpid(kid, &st, 0);
    check("the reader got 1 MiB", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* writev and readv on a datagram socket: one datagram, gathered and scattered */
    int sv[2];
    socketpair(AF_UNIX, SOCK_DGRAM, 0, sv);
    struct iovec two[2] = { { "ab", 2 }, { "cde", 3 } };
    check("writev of a datagram", writev(sv[0], two, 2) == 5);
    char got[8] = { 0 };
    check("one datagram of the two iovecs", recv(sv[1], got, sizeof got, MSG_DONTWAIT) == 5 && !memcmp(got, "abcde", 5));
    send(sv[0], "vwxyz", 5, 0);
    char x[2], y[8] = { 0 };
    struct iovec in[2] = { { x, 2 }, { y, 8 } };
    check("readv of a datagram", readv(sv[1], in, 2) == 5 && !memcmp(x, "vw", 2) && !memcmp(y, "xyz", 3));
    close(sv[0]);
    close(sv[1]);
    close(zero);
    close(fd);
}

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    ro = mmap(0, pg, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    none = mmap(0, pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unmapped = mmap(0, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(unmapped, pg);

    OUT("uname", syscall(SYS_uname, b));
    OUT("clock_gettime", syscall(SYS_clock_gettime, CLOCK_MONOTONIC, b));

    /* files, time, limits (syscall.c) */
    int dir = open("/", O_RDONLY | O_DIRECTORY);
#ifdef SYS_fstat
    OUT("fstat", syscall(SYS_fstat, 0, b));
#endif
    OUT("statx", syscall(SYS_statx, AT_FDCWD, "/", 0, 0x7ff, b));
    OUT("getdents64", syscall(SYS_getdents64, dir, b, 4096));
    OUT("getcwd", syscall(SYS_getcwd, b, 256));
    OUT("readlink", syscall(SYS_readlinkat, AT_FDCWD, "/proc/self/exe", b, 64));
#ifdef SYS_statfs
    OUT("statfs", syscall(SYS_statfs, "/", b));
#endif
#ifdef SYS_gettimeofday
    OUT("gettimeofday", syscall(SYS_gettimeofday, b, 0));
#endif
    OUT("clock_getres", syscall(SYS_clock_getres, 0, b));
    OUT("getitimer", syscall(SYS_getitimer, 0, b));
#ifdef SYS_getrlimit                    /* (loongarch64 has prlimit64 alone) */
    OUT("getrlimit", syscall(SYS_getrlimit, 7, b));
#endif
    OUT("getrusage", syscall(SYS_getrusage, 0, b));
    OUT("sysinfo", syscall(SYS_sysinfo, b));
    OUT("getrandom", syscall(SYS_getrandom, b, 16, 0));
    OUT("pipe2", syscall(SYS_pipe2, b, 0));
    OUT("sched_getaffinity", syscall(SYS_sched_getaffinity, 0, 8, b));
    OUT("rt_sigpending", syscall(SYS_rt_sigpending, b, NSIG8));
#ifdef SYS_nanosleep
    IN("nanosleep", syscall(SYS_nanosleep, b, 0));
#endif
#ifdef SYS_setrlimit
    IN("setrlimit", syscall(SYS_setrlimit, 7, b));
#endif
    struct timespec now = { 0, 0 };
    IN("ppoll", syscall(SYS_ppoll, b, 1, &now, 0, 8));
    IN("pselect6", syscall(SYS_pselect6, 1, b, 0, 0, &now, 0));
#ifdef SYS_poll
    IN("poll", syscall(SYS_poll, b, 1, 0));
#ifdef SYS__newselect                   /* (powerpc: the older number is of no use there) */
#undef SYS_select
#define SYS_select SYS__newselect
#endif
    IN("select", syscall(SYS_select, 1, b, 0, 0, 0));
#endif
    IN("readv iov", syscall(SYS_readv, 0, b, 1));
    IN("utimensat", syscall(SYS_utimensat, AT_FDCWD, "/tmp", b, 0));
    IN("clone3", syscall(SYS_clone3, b, 88));
    IN("openat2", syscall(SYS_openat2, AT_FDCWD, "/", b, 24));

    /* timers, events, IPC */
    int tfd = timerfd_create(CLOCK_MONOTONIC, 0), ep = epoll_create1(0);
    OUT("timerfd_gettime", syscall(SYS_timerfd_gettime, tfd, b));
    IN("timerfd_settime", syscall(SYS_timerfd_settime, tfd, 0, b, 0));
    IN("epoll_ctl", syscall(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, tfd, b));
    int tid;                            /* (the kernel's; the C library's timer_t is a pointer) */
    struct sigevent sev = { .sigev_notify = SIGEV_NONE };
    syscall(SYS_timer_create, CLOCK_MONOTONIC, &sev, &tid);
    OUT("timer_gettime", syscall(SYS_timer_gettime, tid, b));
    IN("timer_settime", syscall(SYS_timer_settime, tid, 0, b, 0));
    int sem = semget(IPC_PRIVATE, 1, 0600);
#ifdef SYS_semop                        /* (powerpc: SEMTIMEDOP) */
    IN("semop", syscall(SYS_semop, sem, b, 1));
#endif
    OUT("semctl IPC_STAT", syscall(SYS_semctl, sem, 0, IPC_STAT, b));
    semctl(sem, 0, IPC_RMID);
    uint32_t word = 0;
    IN("futex timeout", syscall(SYS_futex, &word, 0 /* FUTEX_WAIT */, 0, b, 0, 0));
    IN("futex word", syscall(SYS_futex, b, 0, 0, 0, 0, 0));
    int efd = eventfd(1, 0);
    (void)efd;

    /* signals, processes */
    IN("rt_sigaction", syscall(SYS_rt_sigaction, SIGUSR1, b, 0, NSIG8));
    OUT("rt_sigaction old", syscall(SYS_rt_sigaction, SIGUSR1, 0, b, NSIG8));
    IN("rt_sigprocmask", syscall(SYS_rt_sigprocmask, SIG_BLOCK, b, 0, NSIG8));
    OUT("rt_sigprocmask old", syscall(SYS_rt_sigprocmask, SIG_BLOCK, 0, b, NSIG8));
    IN("sigaltstack", syscall(SYS_sigaltstack, b, 0));
    OUT("sigaltstack old", syscall(SYS_sigaltstack, 0, b));
    IN("execve argv", syscall(SYS_execve, "/bin/true", b, 0));
    OUT("wait4 status", wait_bad(b));

    /* sockets, terminals */
    int sv[2], udp = socket(AF_INET, SOCK_DGRAM, 0);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    socklen_t len = 16;
    OUT("socketpair", syscall(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, b));
    OUT("getsockname", syscall(SYS_getsockname, udp, b, &len));
    IN("bind", syscall(SYS_bind, udp, b, 16));
    IN("sendto", syscall(SYS_sendto, sv[0], b, 16, 0, 0, 0));
    IN("sendmsg", syscall(SYS_sendmsg, sv[0], b, 0));
    IN("setsockopt", syscall(SYS_setsockopt, udp, SOL_SOCKET, SO_RCVBUF, b, 4));
    OUT("getsockopt", syscall(SYS_getsockopt, udp, SOL_SOCKET, SO_TYPE, b, &len));
    int ptm = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (ptm >= 0) {
#ifdef __powerpc64__                    /* (the kernel's structure's size is in it, not the C library's) */
#undef TCGETS
#undef TCSETS
#define TCGETS 0x402C7413
#define TCSETS 0x802C7414
#endif
        OUT("TCGETS", syscall(SYS_ioctl, ptm, TCGETS, b));
        IN("TCSETS", syscall(SYS_ioctl, ptm, TCSETS, b));
        OUT("TIOCGWINSZ", syscall(SYS_ioctl, ptm, TIOCGWINSZ, b));
        OUT("TIOCGPTN", syscall(SYS_ioctl, ptm, TIOCGPTN, b));
    }
    OUT("prctl PR_GET_NAME", syscall(SYS_prctl, 16 /* PR_GET_NAME */, b));
    gid_t g0 = 0;
    setgroups(1, &g0);                  /* (one group at least: none, and nothing is written) */
    OUT("getgroups", syscall(SYS_getgroups, 32, b));
    IN("capget", syscall(SYS_capget, b, 0));

    data_paths();

    if (bad)
        return 1;
    printf("efaulttest: ok\n");
    return 0;
}
