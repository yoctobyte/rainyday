/* cgroup v2's freezer (cgroup.freeze): a frozen cgroup's threads stop (a
   busy one stops counting), cgroup.events says frozen 1 once all have,
   a blocked read is not failed by it (it runs again once thawed), nor
   a poll by a freeze thawed at once, a
   signal waits for the thaw but SIGKILL kills, nothing is told to the
   parent's waitpid, a process moved in stops and one moved out goes on,
   a child cgroup is frozen with its parent. As root; on Linux the same.
   Prints "freezetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CG "/tmp/freezecg"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("freezetest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static int put(const char *file, const char *s)
{
    int fd = open(file, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

static const char *get(const char *file)
{
    static char b[256];
    int fd = open(file, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    close(fd);
    b[n < 0 ? 0 : n] = 0;
    return b;
}

static void nap(double s)
{
    struct timespec t = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };
    while (nanosleep(&t, &t) && errno == EINTR)
        ;
}

/* cgroup.events' frozen within secs? */
static int frozen(const char *cg, int want, double secs)
{
    char f[128];
    snprintf(f, sizeof f, CG "/%s/cgroup.events", cg);
    for (double t = 0; t < secs; t += 0.01) {
        const char *e = strstr(get(f), "frozen ");
        if (e && e[7] - '0' == want)
            return 1;
        nap(0.01);
    }
    return 0;
}

static volatile unsigned long *shared;  /* [0] the busy child's count, [1] SIGUSR1 seen, [2] the reader's result, [3] the poller's */

static void on_usr1(int s)
{
    (void)s;
    shared[1] = 1;
}

static pid_t child_in(const char *cg, void (*fn)(void))
{
    pid_t c = fork();
    if (c == 0) {
        char f[128];
        snprintf(f, sizeof f, CG "/%s/cgroup.procs", cg);
        if (put(f, "0"))
            _exit(99);
        fn();
        _exit(0);
    }
    return c;
}

static void counting(void)
{
    signal(SIGUSR1, on_usr1);
    for (;;)
        shared[0]++;
}

static int rfd[2];

static void reading(void)
{
    char b[8];
    ssize_t n = read(rfd[0], b, sizeof b);
    shared[2] = n == 5 && !memcmp(b, "hello", 5) ? 1 : n < 0 ? 100 + (unsigned long)errno : 2;
}

/* poll (never restarted by SA_RESTART, so a leaked EINTR shows) */
static void polling(void)
{
    /* on the parent's CPU and below it, so that it may run only after the
       thaw (the scheduler's wakeup preemption may still let it in first:
       the old kernel passed this too, 6 runs of 6) */
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(0, &one);
    sched_setaffinity(0, sizeof one, &one);
    struct sched_param sp = { 0 };
    sched_setscheduler(0, SCHED_IDLE, &sp);
    struct pollfd pf = { rfd[0], POLLIN, 0 };
    int n = poll(&pf, 1, -1);
    shared[3] = n == 1 ? 1 : n < 0 ? 100 + (unsigned long)errno : 2;
}

static void move(const char *cg, pid_t p)
{
    char f[128], v[16];
    snprintf(f, sizeof f, CG "/%s/cgroup.procs", cg);
    snprintf(v, sizeof v, "%d", p);
    CHECK(put(f, v) == 0, "%d into %s", p, cg);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (geteuid() != 0) {
        printf("freezetest: not root, skipped\nfreezetest: ok\n");
        return 0;
    }
    shared = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0) && errno != EBUSY) {
        printf("freezetest: no cgroup2 (%d), skipped\nfreezetest: ok\n", errno);
        return 0;
    }
    CHECK(access(CG "/cgroup.freeze", F_OK) != 0, "the root has no cgroup.freeze");
    rmdir(CG "/g/h"), rmdir(CG "/g"), rmdir(CG "/o");
    CHECK(mkdir(CG "/g", 0755) == 0 && mkdir(CG "/o", 0755) == 0, "mkdir");
    CHECK(strcmp(get(CG "/g/cgroup.freeze"), "0\n") == 0 && strstr(get(CG "/g/cgroup.events"), "frozen 0"), "not frozen at first");
    CHECK(put(CG "/g/cgroup.freeze", "2") < 0 && errno == EINVAL, "2 refused");

    /* a busy child stops counting, and counts again */
    pid_t c = child_in("g", counting);
    nap(0.1);
    CHECK(put(CG "/g/cgroup.freeze", "1") == 0, "freeze");
    CHECK(frozen("g", 1, 2), "g frozen: %s", get(CG "/g/cgroup.events"));
    unsigned long a = shared[0];
    nap(0.2);
    unsigned long b = shared[0];
    CHECK(a == b && a > 0, "the busy child stopped counting: %lu then %lu", a, b);
    int st;
    CHECK(waitpid(c, &st, WNOHANG | WUNTRACED) == 0, "no stop told to waitpid");
    kill(c, SIGUSR1);
    nap(0.2);
    CHECK(shared[1] == 0, "SIGUSR1 waits for the thaw");

    /* a child cgroup is frozen with its parent; moved out, a process goes on */
    CHECK(mkdir(CG "/g/h", 0755) == 0 && frozen("g/h", 1, 1), "g/h frozen with g: %s", get(CG "/g/h/cgroup.events"));
    rmdir(CG "/g/h");
    move("o", c);
    nap(0.2);
    CHECK(shared[0] != b && shared[1] == 1, "moved out: it counts again, SIGUSR1 seen (%lu %lu)", shared[0], shared[1]);
    move("g", c);
    nap(0.1);
    a = shared[0];
    nap(0.2);
    CHECK(shared[0] == a && frozen("g", 1, 1), "moved in: stopped again (%lu, %lu)", a, shared[0]);
    CHECK(put(CG "/g/cgroup.freeze", "0") == 0 && frozen("g", 0, 1), "thawed");
    nap(0.1);
    CHECK(shared[0] != a, "it counts again");

    /* SIGKILL kills a frozen one */
    put(CG "/g/cgroup.freeze", "1");
    CHECK(frozen("g", 1, 2), "frozen again");
    kill(c, SIGKILL);
    CHECK(waitpid(c, &st, 0) == c && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "SIGKILL kills it frozen");
    put(CG "/g/cgroup.freeze", "0");

    /* a blocked read: frozen, and not failed by it */
    if (pipe(rfd))
        return 1;
    shared[2] = 0;
    c = child_in("g", reading);
    nap(0.1);
    put(CG "/g/cgroup.freeze", "1");
    CHECK(frozen("g", 1, 2), "a reader frozen: %s", get(CG "/g/cgroup.events"));
    CHECK(write(rfd[1], "hello", 5) == 5, "written");
    nap(0.2);
    CHECK(shared[2] == 0, "frozen, it has not read yet (%lu)", shared[2]);
    put(CG "/g/cgroup.freeze", "0");
    CHECK(waitpid(c, &st, 0) == c && WIFEXITED(st), "the reader finished");
    CHECK(shared[2] == 1, "its read ran again and got it, no EINTR (%lu)", shared[2]);

    /* frozen and thawed at once, again and again: the freeze may break
       the poll and be gone before the poller looks; the poll still runs
       on (Linux's freezer never makes a call fail) */
    if (pipe(rfd))
        return 1;
    shared[3] = 0;
    c = child_in("g", polling);
    nap(0.1);
    cpu_set_t all, one;
    sched_getaffinity(0, sizeof all, &all);
    CPU_ZERO(&one);
    CPU_SET(0, &one);
    sched_setaffinity(0, sizeof one, &one);
    for (int i = 0; i < 300 && !shared[3]; i++) {
        put(CG "/g/cgroup.freeze", "1");
        put(CG "/g/cgroup.freeze", "0");
        if (i % 10 == 9)
            nap(0.002);
    }
    sched_setaffinity(0, sizeof all, &all);
    CHECK(shared[3] == 0, "the poller waits through freezes and thaws (%lu)", shared[3]);
    CHECK(write(rfd[1], "x", 1) == 1, "written to the poller");
    CHECK(waitpid(c, &st, 0) == c && WIFEXITED(st), "the poller finished");
    CHECK(shared[3] == 1, "its poll saw the data, no EINTR (%lu)", shared[3]);

    rmdir(CG "/g"), rmdir(CG "/o");
    umount(CG);
    rmdir(CG);
    printf(bad ? "freezetest: FAILED\n" : "freezetest: ok\n");
    return bad;
}
