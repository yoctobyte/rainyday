/* Rainyday: a bad user pointer is EFAULT, never a kill (ticket 0024).
   The kernel reads and writes user memory only through its copy routines,
   which turn a fault into EFAULT: a buffer that is not mapped, mapped
   read-only (for a result), PROT_NONE, or a kernel address. Each syscall
   family converted so far is called with each kind of bad pointer; the
   process must live and get EFAULT. Prints "efaulttest: ok". */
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
    long r = syscall(SYS_wait4, kid, b, 0, 0);
    int e = errno;
    waitpid(kid, 0, 0);
    errno = e;
    return r;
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
    OUT("fstat", syscall(SYS_fstat, 0, b));
    OUT("statx", syscall(SYS_statx, AT_FDCWD, "/", 0, 0x7ff, b));
    OUT("getdents64", syscall(SYS_getdents64, dir, b, 4096));
    OUT("getcwd", syscall(SYS_getcwd, b, 256));
    OUT("readlink", syscall(SYS_readlink, "/proc/self/exe", b, 64));
    OUT("statfs", syscall(SYS_statfs, "/", b));
    OUT("gettimeofday", syscall(SYS_gettimeofday, b, 0));
    OUT("clock_getres", syscall(SYS_clock_getres, 0, b));
    OUT("getitimer", syscall(SYS_getitimer, 0, b));
    OUT("getrlimit", syscall(SYS_getrlimit, 7, b));
    OUT("getrusage", syscall(SYS_getrusage, 0, b));
    OUT("sysinfo", syscall(SYS_sysinfo, b));
    OUT("getrandom", syscall(SYS_getrandom, b, 16, 0));
    OUT("pipe2", syscall(SYS_pipe2, b, 0));
    OUT("sched_getaffinity", syscall(SYS_sched_getaffinity, 0, 8, b));
    OUT("rt_sigpending", syscall(SYS_rt_sigpending, b, 8));
    IN("nanosleep", syscall(SYS_nanosleep, b, 0));
    IN("setrlimit", syscall(SYS_setrlimit, 7, b));
    IN("poll", syscall(SYS_poll, b, 1, 0));
    IN("select", syscall(SYS_select, 1, b, 0, 0, 0));
    IN("readv iov", syscall(SYS_readv, 0, b, 1));
    IN("utimensat", syscall(SYS_utimensat, AT_FDCWD, "/tmp", b, 0));
    IN("clone3", syscall(SYS_clone3, b, 88));
    IN("openat2", syscall(SYS_openat2, AT_FDCWD, "/", b, 24));

    /* timers, events, IPC */
    int tfd = timerfd_create(CLOCK_MONOTONIC, 0), ep = epoll_create1(0);
    OUT("timerfd_gettime", syscall(SYS_timerfd_gettime, tfd, b));
    IN("timerfd_settime", syscall(SYS_timerfd_settime, tfd, 0, b, 0));
    IN("epoll_ctl", syscall(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, tfd, b));
    timer_t tid;
    struct sigevent sev = { .sigev_notify = SIGEV_NONE };
    syscall(SYS_timer_create, CLOCK_MONOTONIC, &sev, &tid);
    OUT("timer_gettime", syscall(SYS_timer_gettime, tid, b));
    IN("timer_settime", syscall(SYS_timer_settime, tid, 0, b, 0));
    int sem = semget(IPC_PRIVATE, 1, 0600);
    IN("semop", syscall(SYS_semop, sem, b, 1));
    OUT("semctl IPC_STAT", syscall(SYS_semctl, sem, 0, IPC_STAT, b));
    semctl(sem, 0, IPC_RMID);
    uint32_t word = 0;
    IN("futex timeout", syscall(SYS_futex, &word, 0 /* FUTEX_WAIT */, 0, b, 0, 0));
    IN("futex word", syscall(SYS_futex, b, 0, 0, 0, 0, 0));
    int efd = eventfd(1, 0);
    (void)efd;

    /* signals, processes */
    IN("rt_sigaction", syscall(SYS_rt_sigaction, SIGUSR1, b, 0, 8));
    OUT("rt_sigaction old", syscall(SYS_rt_sigaction, SIGUSR1, 0, b, 8));
    IN("rt_sigprocmask", syscall(SYS_rt_sigprocmask, SIG_BLOCK, b, 0, 8));
    OUT("rt_sigprocmask old", syscall(SYS_rt_sigprocmask, SIG_BLOCK, 0, b, 8));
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

    if (bad)
        return 1;
    printf("efaulttest: ok\n");
    return 0;
}
