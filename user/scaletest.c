/* scaletest (0192): how system-call-heavy loads scale with the CPUs. One
   worker per online CPU (pairs for the ping-pongs), each mode for SECS
   seconds; prints the total rate and, under Rainyday, the time the
   workers waited for the big lock (/proc/kprof's lockN lines, root).
   Modes: getpid (no shared state: without the big lock since 0192's
   step 2), getppid (the same, under the lock), pipe (a ping-pong per pair), futex (a
   wake/wait ping-pong per pair), tcp (a loopback stream per pair, 64 KiB
   writes). The same static binary runs on Linux for comparison
   (taskset -c 0-N-1). Always passes: it measures. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SECS 2

static volatile uint64_t *counts;       /* shared: one slot per worker */
static volatile int *stop;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void w_getppid(int me, long nr)
{
    uint64_t n = 0;
    while (!*stop) {
        for (int i = 0; i < 256; i++)
            syscall(nr);
        n += 256;
        counts[me] = n;
    }
}

static void w_pipe(int me, int rd, int wr, int first)
{
    char b = 0;
    uint64_t n = 0;
    if (first && write(wr, &b, 1) != 1)
        return;
    while (!*stop) {
        if (read(rd, &b, 1) != 1 || write(wr, &b, 1) != 1)
            break;
        counts[me] = ++n;
    }
}

static long futex(volatile int *a, int op, int v)
{
    return syscall(SYS_futex, a, op, v, 0, 0, 0);
}

static void w_futex(int me, volatile int *word, int mine)
{
    uint64_t n = 0;
    while (!*stop) {
        while (*word != mine && !*stop)
            futex(word, FUTEX_WAIT, !mine);
        if (*stop)
            break;
        *word = !mine;
        futex(word, FUTEX_WAKE, 1);
        counts[me] = ++n;
    }
    *word = !mine;
    futex(word, FUTEX_WAKE, 1);
}

/* tfutex (0192 stage B): the same between two threads of one process,
   private futexes (which a CONFIG_BIGLOCK=n kernel waits on without the
   big lock) */
struct tf_arg { int me; volatile int *word; int mine; };
static void *tf_thread(void *a)
{
    struct tf_arg *t = a;
    uint64_t n = 0;
    while (!*stop) {
        while (*t->word != t->mine && !*stop)
            futex(t->word, FUTEX_WAIT_PRIVATE, !t->mine);
        if (*stop)
            break;
        *t->word = !t->mine;
        futex(t->word, FUTEX_WAKE_PRIVATE, 1);
        counts[t->me] = ++n;
    }
    *t->word = !t->mine;
    futex(t->word, FUTEX_WAKE_PRIVATE, 1);
    return 0;
}

static void w_tfutex(int me)
{
    static volatile int word;
    struct tf_arg a = { me, &word, 0 }, b = { me + 1, &word, 1 };
    pthread_t t;
    if (pthread_create(&t, 0, tf_thread, &b))
        return;
    tf_thread(&a);
    pthread_join(t, 0);
}

static void w_tcp_send(int me, int s)
{
    static char buf[65536];
    uint64_t n = 0;
    while (!*stop) {
        ssize_t k = write(s, buf, sizeof buf);
        if (k <= 0)
            break;
        n += (uint64_t)k;
        counts[me] = n >> 20;           /* MiB */
    }
}

static void w_tcp_recv(int s)
{
    static char buf[65536];
    while (!*stop && read(s, buf, sizeof buf) > 0)
        ;
}

static int tcp_pair(int *a, int *b)
{
    /* loopback up (the units' initrd leaves it down) */
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq ifr = { 0 };
    strcpy(ifr.ifr_name, "lo");
    if (c >= 0 && ioctl(c, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(c, SIOCSIFFLAGS, &ifr);
    }
    if (c >= 0)
        close(c);
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(0x7f000001) };
    socklen_t len = sizeof sa;
    if (l < 0 || bind(l, (void *)&sa, sizeof sa) < 0 || listen(l, 1) < 0 || getsockname(l, (void *)&sa, &len) < 0)
        return -1;
    *a = socket(AF_INET, SOCK_STREAM, 0);
    if (*a < 0 || connect(*a, (void *)&sa, sizeof sa) < 0)
        return -1;
    *b = accept(l, 0, 0);
    close(l);
    return *b < 0 ? -1 : 0;
}

static int kprof_ctl(const char *v)
{
    int fd = open("/proc/kprof", O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, v, 1) == 1 ? 0 : -1;
    close(fd);
    return r;
}

/* the big lock's waits (lockN lines: "name tgid lockN count ns") in seconds */
static double kprof_lockwait(void)
{
    FILE *f = fopen("/proc/kprof", "r");
    if (!f)
        return -1;
    char name[64], what[32];
    long tgid;
    unsigned long long count, ns, sum = 0;
    while (fscanf(f, "%63s %ld %31s %llu %llu", name, &tgid, what, &count, &ns) == 5)
        if (!strncmp(what, "lock", 4) && what[4] >= '0' && what[4] <= '9')
            sum += ns;
    fclose(f);
    return sum / 1e9;
}

static void run(const char *mode, int ncpu)
{
    int single = !strcmp(mode, "getppid") || !strcmp(mode, "getpid");
    int nw = single ? ncpu : ncpu & ~1;
    if (nw < 2 && !single)
        nw = 2;
    memset((void *)counts, 0, 64 * sizeof *counts);
    *stop = 0;
    volatile int *words = (volatile int *)(counts + 64);
    int prof = kprof_ctl("1") == 0;
    pid_t pids[64];
    int np = 0;
    for (int w = 0; w < nw; w += single ? 1 : 2) {
        if (single) {
            if ((pids[np++] = fork()) == 0)
                w_getppid(w, !strcmp(mode, "getpid") ? SYS_getpid : SYS_getppid), _exit(0);
        } else if (!strcmp(mode, "pipe")) {
            int ab[2], ba[2];
            if (pipe(ab) || pipe(ba))
                break;
            if ((pids[np++] = fork()) == 0)
                w_pipe(w, ba[0], ab[1], 1), _exit(0);
            if ((pids[np++] = fork()) == 0)
                w_pipe(w + 1, ab[0], ba[1], 0), _exit(0);
            close(ab[0]), close(ab[1]), close(ba[0]), close(ba[1]);
        } else if (!strcmp(mode, "tfutex")) {
            if ((pids[np++] = fork()) == 0)
                w_tfutex(w), _exit(0);
        } else if (!strcmp(mode, "futex")) {
            volatile int *word = words + w;
            *word = 0;
            if ((pids[np++] = fork()) == 0)
                w_futex(w, word, 0), _exit(0);
            if ((pids[np++] = fork()) == 0)
                w_futex(w + 1, word, 1), _exit(0);
        } else {
            int a, b;
            if (tcp_pair(&a, &b) < 0)
                break;
            if ((pids[np++] = fork()) == 0)
                w_tcp_send(w, a), _exit(0);
            if ((pids[np++] = fork()) == 0)
                w_tcp_recv(b), _exit(0);
            close(a), close(b);
        }
    }
    double t0 = now();
    usleep(SECS * 1000000);
    uint64_t total = 0;
    for (int w = 0; w < 64; w++)
        total += counts[w];
    double dt = now() - t0;
    *stop = 1;
    for (int i = 0; i < np; i++)
        kill(pids[i], SIGKILL);
    for (int i = 0; i < np; i++)
        waitpid(pids[i], 0, 0);
    double lw = prof ? (kprof_ctl("0"), kprof_lockwait()) : -1;
    const char *unit = !strcmp(mode, "tcp") ? "MiB/s" : single ? "calls/s" : "rounds/s";
    if (lw >= 0)
        printf("scaletest: %-7s %2d CPUs %2d workers %12.0f %s, big lock waited %.3f s of %.1f\n",
               mode, ncpu, np, total / dt, unit, lw, np * dt);
    else
        printf("scaletest: %-7s %2d CPUs %2d workers %12.0f %s\n", mode, ncpu, np, total / dt, unit);
}

int main(int argc, char **argv)
{
    int ncpu = argc > 1 ? atoi(argv[1]) : (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1)
        ncpu = 1;
    if (ncpu > 32)
        ncpu = 32;
    void *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED)
        return 1;
    counts = m;
    stop = (volatile int *)((char *)m + 4000);
    signal(SIGPIPE, SIG_IGN);
    const char *modes[] = { "getpid", "getppid", "pipe", "futex", "tfutex", "tcp" };
    for (int i = 0; i < 6; i++)
        run(modes[i], ncpu);
    printf("scaletest: ok\n");
    return 0;
}
