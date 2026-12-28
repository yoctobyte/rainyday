/* Rainyday: random system calls (ticket 0055). A root supervisor forks
   one generation after another; each drops to uid 1000 under small
   limits (12 processes of 48 MiB, 4 MiB files, 128 descriptors), opens
   a descriptor of every kind a user may, and makes calls with arguments
   drawn from a table of shapes (pointers valid, read-only, unmapped,
   kernel, wrapping, ending at a guard page; lengths 0, a page, huge;
   descriptors; paths). A panic, or a broken invariant under invariants=N, is a
   finding: the generation's number replays it (its calls are the same).

   The kernel's command line says what to do (tools/fuzz.sh sets it):
     fuzz.seed=S     the run's seed (default 1)
     fuzz.min=M      minutes (default 1)
     fuzz.gen=G      the first generation (to replay one: with fuzz.gens=1)
     fuzz.gens=N     at most N generations
     fuzz.trace=1    each call printed before it is made (slow: for a replay)
     fuzz.diff=1     each generation's first DIFF calls' results printed
                     ("fz-res G: nr.e nr.e ...", e 0 for success, else the
                     errno), to compare with Linux (tools/fuzzdiff.py)
   Prints "fuzz: ok (G generations, N calls)" at the end. Builds on Linux
   too (the calls are Linux's x86-64 numbers). */
#define _GNU_SOURCE
#include <errno.h>
#include <ftw.h>
#include <fcntl.h>
#include <grp.h>
#include <mqueue.h>
#include <sys/inotify.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/signalfd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define UID 1000
#define CALLS 3000                      /* per generation, at most */
#define NSYS 460                        /* x86-64 numbers below this */
#define BUF (64 * 1024)
#define DIFF 200
#define SHARED (64 * 1024)              /* count, the last call, the ring (from 8), results (from 512) */

static uint64_t rs;
static uint64_t rnd(void)               /* xorshift64* */
{
    rs ^= rs >> 12;
    rs ^= rs << 25;
    rs ^= rs >> 27;
    return rs * 2685821657736338717ULL;
}

static char *buf, *ro;                  /* BUF bytes then a PROT_NONE page; a read-only page */
static int fds[40], nfds;
static int trace, diff;

static const char *const paths[] = {
    "/tmp/fz/a", "/tmp/fz/d/b", "/tmp/fz/f", ".", "..", "/", "/proc/self/mem", "/proc/self/maps",
    "/dev/null", "/dev/zero", "/tmp/fz", "/proc/self/fd/0", "/tmp/fz/l", "", "/nonexistent/x",
};

static uint64_t arg_path(void)          /* a path, in the buffer (it may be scribbled on: so be it) */
{
    const char *p = paths[rnd() % (sizeof paths / sizeof *paths)];
    char *at = buf + BUF - 512 + (rnd() % 8) * 64;
    strncpy(at, p, 63);
    at[63] = 0;
    return (uint64_t)(uintptr_t)at;
}

static uint64_t arg(void)
{
    switch (rnd() % 17) {
    case 0: return 0;
    case 1: return 1;
    case 2: return (uint64_t)-1;
    case 3: return rnd() % 65;
    case 4: return 4096;
    case 5: return 1ULL << (32 + rnd() % 16);
    case 6: return rnd();
    case 7: return (uint64_t)(uintptr_t)(buf + (rnd() % (BUF / 8)) * 8);
    case 8: return arg_path();
    case 9: return (uint64_t)(uintptr_t)(ro + (rnd() % 512) * 8);
    case 10: return 0x1000 + (rnd() % 256) * 4096;
    case 11: return 0xffff800000000000ULL + (rnd() % 4096) * 4096;
    case 12: return 0xfffffffffffff000ULL + rnd() % 4096;
    case 13: return nfds ? (uint64_t)fds[rnd() % nfds] : 0;
    case 14: return 1ULL << (rnd() % 32);
    case 15: return (uint64_t)(uintptr_t)(buf + BUF - 1 - rnd() % 64);     /* runs into the guard page */
    default: return (uint64_t)(rnd() % 4) - 1;                             /* -1 .. 2 */
    }
}

/* calls whose first argument is a descriptor (x86-64 numbers): given one
   most of the time, AT_FDCWD at times for the *at ones, or they all end
   at EBADF (ticket 0055: 9% of calls did) */
static const unsigned short fd_first[] = {
    0, 1, 3, 5, 8, 16, 17, 18, 19, 20, 40, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 54, 55,
    72, 73, 74, 75, 77, 78, 81, 91, 93, 138, 187, 190, 193, 196, 199, 217, 221, 232, 233, 254,
    257, 258, 259, 260, 261, 262, 263, 264, 265, 266, 267, 268, 269, 275, 276, 277, 278, 280,
    281, 282, 285, 286, 287, 288, 295, 296, 299, 303, 304, 306, 307, 308, 316, 322, 326, 327,
    328, 332, 424, 426, 428, 429, 431, 432, 433, 438, 439, 440, 441, 442, 443, 445, 446,
};

static int is_fd_first(long nr)
{
    for (unsigned i = 0; i < sizeof fd_first / sizeof *fd_first; i++)
        if (fd_first[i] == nr)
            return 1;
    return 0;
}

/* a shaped argument: one a call may take (a descriptor, a buffer, a path,
   a small length, a few flags): half the calls get these only, so they
   go past the first check */
static uint64_t shaped(int k, long nr)
{
    if (k == 0 && is_fd_first(nr) && nfds)
        return rnd() % 8 == 0 && nr >= 257 ? (uint64_t)-100 : (uint64_t)fds[rnd() % nfds];
    switch (rnd() % 8) {
    case 0: return 0;
    case 1: return (uint64_t)1 << (rnd() % 13);         /* 1 .. 4096 */
    case 2: return (uint64_t)(uintptr_t)(buf + (rnd() % (BUF / 8)) * 8);
    case 3: case 4: return arg_path();
    case 5: return nfds ? (uint64_t)fds[rnd() % nfds] : 0;
    case 6: return rnd() % 16;
    default: return (uint64_t)(uintptr_t)buf;
    }
}

static void nothing(int s) { (void)s; }

/* the watchdog: SIGALRM every 20 ms, handled, not blocked; a blocking
   call ends with EINTR (re-armed after a call that may have undone it) */
static void watchdog(void)
{
    struct sigaction sa = { .sa_handler = nothing };
    sigaction(SIGALRM, &sa, 0);
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &m, 0);
    struct itimerval it = { { 0, 20000 }, { 0, 20000 } };
    setitimer(ITIMER_REAL, &it, 0);
}

static void generation(uint64_t seed, uint64_t g, volatile uint64_t *count)
{
    setpgid(0, 0);
    /* within the VM's memory together (12 x 48 MiB): with no OOM killer, a
       generation that took it all would fail others' page faults, the
       supervisor's too (ticket 0066) */
    struct rlimit l = { 12, 12 };
    setrlimit(RLIMIT_NPROC, &l);
    l.rlim_cur = l.rlim_max = 48ULL << 20;
    setrlimit(RLIMIT_AS, &l);
    l.rlim_cur = l.rlim_max = 4ULL << 20;
    setrlimit(RLIMIT_FSIZE, &l);
    l.rlim_cur = l.rlim_max = 128;
    setrlimit(RLIMIT_NOFILE, &l);
    l.rlim_cur = l.rlim_max = 0;
    setrlimit(RLIMIT_CORE, &l);
    if (setgroups(0, 0) < 0 || setresgid(UID, UID, UID) < 0 || setresuid(UID, UID, UID) < 0)
        _exit(2);
    if (chdir("/tmp/fz") < 0)
        _exit(2);
    /* its calls write what they like to 0..2: not to the console (a trace
       goes to 99, which they may also write to: so be it) */
    if (trace)
        dup2(2, 99);
    int nul = open("/dev/null", O_RDWR);
    dup2(nul, 0), dup2(nul, 1), dup2(nul, 2);
    close(nul);
    rs = seed * 0x9E3779B97F4A7C15ULL + g * 0xBF58476D1CE4E5B9ULL + 1;
    for (int i = 0; i < 16; i++)
        rnd();
    buf = mmap(0, BUF + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ro = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED || ro == MAP_FAILED)
        _exit(2);
    mprotect(buf + BUF, 4096, PROT_NONE);
    for (int i = 0; i < BUF; i += 8)
        *(uint64_t *)(buf + i) = rnd();
    memset(ro, 0x5a, 4096);
    mprotect(ro, 4096, PROT_READ);
    int p[2], sv[2];
    fds[nfds++] = open("/dev/null", O_RDWR);
    fds[nfds++] = open("/tmp/fz/f", O_RDWR | O_CREAT, 0644);
    if (pipe(p) == 0)
        fds[nfds++] = p[0], fds[nfds++] = p[1];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0)
        fds[nfds++] = sv[0], fds[nfds++] = sv[1];
    fds[nfds++] = eventfd(0, 0);
    fds[nfds++] = epoll_create1(0);
    fds[nfds++] = timerfd_create(CLOCK_MONOTONIC, 0);
    fds[nfds++] = (int)syscall(SYS_memfd_create, "fz", 0);
    fds[nfds++] = socket(AF_INET, SOCK_DGRAM, 0);
    fds[nfds++] = open("/tmp/fz", O_RDONLY | O_DIRECTORY);
    /* every kind of file the kernel has, that a user may open (the rest:
       -1, an EBADF) */
    fds[nfds++] = (int)syscall(SYS_pidfd_open, getpid(), 0);
    struct mq_attr at = { .mq_maxmsg = 4, .mq_msgsize = 64 };
    fds[nfds++] = mq_open("/fz", O_RDWR | O_CREAT, 0600, &at);
    fds[nfds++] = inotify_init1(0);
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGUSR1);
    fds[nfds++] = signalfd(-1, &ss, 0);
    fds[nfds++] = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    fds[nfds++] = open("/dev/tty", O_RDWR | O_NOCTTY);
    fds[nfds++] = open("/dev/urandom", O_RDWR);
    fds[nfds++] = open("/dev/zero", O_RDWR);
    fds[nfds++] = open("/proc/self/mem", O_RDWR);
    fds[nfds++] = open("/proc/self/maps", O_RDONLY);
    if (mkfifo("/tmp/fz/p", 0600) == 0)
        fds[nfds++] = open("/tmp/fz/p", O_RDWR | O_NONBLOCK);
    fds[nfds++] = open("/dev/vfio/vfio", O_RDWR);
    fds[nfds++] = open("/dev/fuse", O_RDWR);
    fds[nfds++] = open("/dev/net/tun", O_RDWR);
    fds[nfds++] = open("/dev/uinput", O_RDWR);
    fds[nfds++] = open("/dev/loop-control", O_RDWR);
    fds[nfds++] = open("/dev/rtc0", O_RDONLY);
    fds[nfds++] = open("/dev/fb0", O_RDWR);
    fds[nfds++] = open("/dev/input/mice", O_RDONLY);
    fds[nfds++] = (int)syscall(SYS_fsopen, "tmpfs", 0);
    fds[nfds++] = socket(AF_INET, SOCK_STREAM, 0);
    fds[nfds++] = socket(AF_UNIX, SOCK_DGRAM, 0);
    fds[nfds++] = socket(AF_NETLINK, SOCK_RAW, 0);
    fds[nfds++] = (int)syscall(SYS_memfd_create, "fz2", 2 /* MFD_ALLOW_SEALING */);
    watchdog();
    for (int i = 0; i < CALLS; i++) {
        long nr;
        do
            nr = (long)(rnd() % NSYS);
        while ((nr > 334 && nr < 424) ||       /* (none there on x86-64: ENOSYS, 30% of calls were) */
               nr == SYS_exit || nr == SYS_exit_group || nr == SYS_rt_sigreturn || nr == SYS_vfork);
        uint64_t a[6];
        int shape = rnd() % 2;
        for (int k = 0; k < 6; k++)
            a[k] = shape ? shaped(k, nr) : arg();
        if (trace) {
            char line[200];
            int n = snprintf(line, sizeof line, "fz %lu.%d: %ld(%lx, %lx, %lx, %lx, %lx, %lx)\n", (unsigned long)g, i,
                             nr, (unsigned long)a[0], (unsigned long)a[1], (unsigned long)a[2], (unsigned long)a[3],
                             (unsigned long)a[4], (unsigned long)a[5]);
            if (write(99, line, (size_t)n) < 0)
                _exit(3);
        }
        count[1] = (uint64_t)nr;
        volatile uint64_t *slot = count + 8 + (i % 32) * 8;    /* the last 32 calls, for a stall */
        slot[0] = (uint64_t)i, slot[1] = (uint64_t)nr;
        for (int k = 0; k < 6; k++)
            slot[2 + k] = a[k];
        errno = 0;
        long r = syscall(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        int e = r == -1 && errno ? errno : 0;   /* (libc's syscall(): -1 and errno, not -errno) */
        if (i < DIFF && syscall(SYS_gettid) == getpgid(0))
            count[512 + i] = (uint64_t)nr << 16 | (uint64_t)e;
        if (r == 0 && (nr == SYS_fork || nr == SYS_clone || nr == SYS_clone3) && syscall(SYS_gettid) != getpgid(0))
            _exit(0);                   /* (a child or thread: no calls of its own, or they'd interleave) */
        if (nr == SYS_rt_sigaction || nr == SYS_rt_sigprocmask || nr == SYS_alarm || nr == SYS_setitimer ||
            nr == SYS_timer_settime)
            watchdog();
        (*count)++;
    }
    _exit(0);
}

static uint64_t param(const char *cl, const char *name, uint64_t dflt)
{
    const char *p = strstr(cl, name);
    return p ? strtoull(p + strlen(name), 0, 10) : dflt;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* every process of uid 1000 killed (a helper of that uid: kill(-1)), and
   the dead reaped (orphans come here: the supervisor is a subreaper) */
static void sweep(void)
{
    pid_t h = fork();
    if (h == 0) {
        if (setresuid(UID, UID, UID) == 0)
            kill(-1, SIGKILL);
        _exit(0);
    }
    if (h > 0)
        waitpid(h, 0, 0);
    while (waitpid(-1, 0, WNOHANG) > 0)
        ;
}

static int rm1(const char *p, const struct stat *st, int t, struct FTW *f)
{
    (void)f;
    if (remove(p) < 0) {                /* (what root cannot remove: worth a look) */
        printf("fz-left %s (type %d, mode %o, links %lu): %s\n", p, t, st ? st->st_mode : 0,
               st ? (unsigned long)st->st_nlink : 0, strerror(errno));
        int d = open(p, O_RDONLY | O_DIRECTORY);
        char b[4096];
        long n;
        while (d >= 0 && (n = syscall(SYS_getdents64, d, b, sizeof b)) > 0)
            for (long o = 0; o < n;) {
                struct { uint64_t ino; int64_t off; unsigned short len; unsigned char type; char name[]; } *e = (void *)(b + o);
                printf("fz-left   entry ino %lu type %u name \"", (unsigned long)e->ino, e->type);
                for (char *c = e->name; *c; c++)
                    printf(*c > 32 && *c < 127 ? "%c" : "\\x%02x", (unsigned char)*c);
                printf("\"\n");
                o += e->len;
            }
        if (d >= 0)
            close(d);
    }
    return 0;
}

/* SysV objects and message queues outlive their makers: the last
   generation's removed (as root: any), or they fill memory over a run */
static void clean_ipc(void)
{
    struct shmid_ds sd;
    int top = shmctl(0, IPC_INFO, &sd);
    for (int i = 0; i <= top && i < 65536; i++) {
        int id = shmctl(i, SHM_STAT_ANY, &sd);
        if (id >= 0)
            shmctl(id, IPC_RMID, 0);
    }
    struct semid_ds xd;
    union { int val; struct semid_ds *buf; } arg = { .buf = &xd };
    struct seminfo si;
    union { int val; struct seminfo *info; } ia = { .info = &si };
    top = semctl(0, 0, IPC_INFO, ia);
    for (int i = 0; i <= top && i < 65536; i++) {
        int id = semctl(i, 0, SEM_STAT_ANY, arg);
        if (id >= 0)
            semctl(id, 0, IPC_RMID);
    }
    struct msqid_ds md;
    top = msgctl(0, IPC_INFO, &md);
    for (int i = 0; i <= top && i < 65536; i++) {
        int id = msgctl(i, MSG_STAT_ANY, &md);
        if (id >= 0)
            msgctl(id, IPC_RMID, 0);
    }
    mq_unlink("/fz");
}

static long mem_free_kib(void)
{
    char b[256] = "";
    int fd = open("/proc/meminfo", O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strstr(b, "MemFree:");
    return p ? strtol(p + 8, 0, 10) : -1;
}

/* each generation a fresh /tmp/fz (the last may have renamed, chmod'd or
   filled it): a uid-1000 directory with a subdirectory, nothing else */
static int fresh(void)
{
    if (rename("/tmp/fz", "/tmp/fz.old") < 0 && errno != ENOENT)
        printf("fz-left rename /tmp/fz: %s\n", strerror(errno));
    chmod("/tmp/fz.old", 0700);
    if (nftw("/tmp/fz.old", rm1, 16, FTW_DEPTH | FTW_PHYS) < 0 && errno != ENOENT)
        printf("fz-left nftw: %s\n", strerror(errno));
    if (mkdir("/tmp/fz", 0755) < 0 || mkdir("/tmp/fz/d", 0755) < 0)
        return -1;
    return chown("/tmp/fz", UID, UID) | chown("/tmp/fz/d", UID, UID);
}

int main(void)
{
    char cl[1024] = "";
    int fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, cl, sizeof cl - 1);
        cl[n > 0 ? n : 0] = 0;
        close(fd);
    }
    uint64_t seed = param(cl, "fuzz.seed=", 1), mins = param(cl, "fuzz.min=", 1);
    uint64_t g0 = param(cl, "fuzz.gen=", 0), gens = param(cl, "fuzz.gens=", (uint64_t)-1);
    trace = (int)param(cl, "fuzz.trace=", 0);
    diff = (int)param(cl, "fuzz.diff=", 0);
    setvbuf(stdout, 0, _IONBF, 0);
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    signal(SIGPIPE, SIG_IGN);
    volatile uint64_t *count = mmap(0, SHARED, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (count == MAP_FAILED)
        return printf("fuzz: FAIL mmap\n"), 1;
    printf("fuzz: seed %lu, %lu min, from generation %lu\n", (unsigned long)seed, (unsigned long)mins,
           (unsigned long)g0);
    double end = now() + (double)mins * 60;
    uint64_t g = g0, done = 0, total = 0, killed = 0, how[66] = { 0 };
    while (now() < end && done < gens) {
        if (fresh() < 0)
            return printf("fuzz: FAIL /tmp/fz: %s\n", strerror(errno)), 1;
        *count = 0;
        printf("fz-gen %lu\n", (unsigned long)g);       /* (a panic's last one: the replay) */
        pid_t c = fork();
        if (c < 0) {
            sweep();
            continue;
        }
        if (c == 0)
            generation(seed, g, count);
        double limit = now() + 3;
        int st, gone = 0;
        while (!gone && now() < limit) {
            pid_t w = waitpid(c, &st, WNOHANG);
            gone = w == c;
            if (!gone)
                usleep(5000);
        }
        killed += !gone;
        if (!gone) {
            char path[64], stat[256] = "";
            snprintf(path, sizeof path, "/proc/%d/stat", c);
            int sf = open(path, O_RDONLY);
            if (sf >= 0) {
                ssize_t n = read(sf, stat, sizeof stat - 1);
                stat[n > 0 ? n : 0] = 0;
                close(sf);
            }
            char *e = strrchr(stat, ')');
            unsigned long ut = 0, stm = 0;
            if (e)
                sscanf(e + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &stm);
            printf("fz-stall %lu: in call %lu, state %c, user %lu system %lu ticks\n", (unsigned long)g,
                   (unsigned long)count[1], e ? e[2] : '?', ut, stm);
            for (int k = 0; trace && k < 32; k++) {
                volatile uint64_t *sl = count + 8 + k * 8;
                printf("fz-last %lu: %lu(%lx, %lx, %lx, %lx, %lx, %lx)\n", (unsigned long)sl[0], (unsigned long)sl[1],
                       (unsigned long)sl[2], (unsigned long)sl[3], (unsigned long)sl[4], (unsigned long)sl[5],
                       (unsigned long)sl[6], (unsigned long)sl[7]);
            }
        }
        if (gone)
            how[WIFSIGNALED(st) ? WTERMSIG(st) & 63 : 64 + (WEXITSTATUS(st) != 0)]++;
        sweep();
        if (!gone)
            waitpid(c, &st, 0);
        clean_ipc();
        total += *count;
        if (diff) {
            uint64_t n = *count < DIFF ? *count : DIFF;
            char line[DIFF * 10 + 32];
            int at = snprintf(line, sizeof line, "fz-res %lu:", (unsigned long)g);
            for (uint64_t k = 0; k < n; k++)
                at += snprintf(line + at, sizeof line - (size_t)at, " %lu.%lu", (unsigned long)(count[512 + k] >> 16),
                               (unsigned long)(count[512 + k] & 0xffff));
            printf("%s\n", line);
        }
        g++, done++;
        if (done % 100 == 0)
            printf("fuzz: generation %lu, %lu calls, %ld KiB free\n", (unsigned long)g, (unsigned long)total,
                   mem_free_kib());
    }
    printf("fuzz: generations ended: exit 0 %lu, exit other %lu", (unsigned long)how[64], (unsigned long)how[65]);
    for (int i = 1; i < 64; i++)
        if (how[i])
            printf(", sig %d %lu", i, (unsigned long)how[i]);
    printf("\n");
    printf("fuzz: ok (%lu generations, %lu calls, %lu stopped by the limit)\n", (unsigned long)done,
           (unsigned long)total, (unsigned long)killed);
    return 0;
}
