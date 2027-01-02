/* Rainyday: resource limits that hold (ticket 0066). Each in a child of
   its own, as root (units run so):
   - RLIMIT_NPROC: a user's forks end in EAGAIN at the limit (its own
     processes counted); root's do not
   - RLIMIT_AS: mmap, brk and mremap may not take the address space past it
   - RLIMIT_DATA: private writable memory may not pass it; shared or
     read-only memory is not data
   - RLIMIT_FSIZE: a write is cut at the limit, then EFBIG and SIGXFSZ;
     truncate and fallocate past it EFBIG; shrinking is fine
   - fs.nr_open: RLIMIT_NOFILE's ceiling (past it EPERM), not above the
     descriptor table's size (EINVAL); fs.file-max kept as written
   - /proc/self/status's SigIgn and SigCgt: an ignored and a caught signal
   Prints "rlimittest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define FAIL(...) (printf("rlimittest: FAIL " __VA_ARGS__), printf("\n"), _exit(1))

static void lim(int r, rlim_t n)
{
    struct rlimit l = { n, n };
    if (setrlimit(r, &l) < 0)
        FAIL("setrlimit %d: %s", r, strerror(errno));
}

static void nproc(void)
{
    lim(RLIMIT_NPROC, 4);
    if (setresgid(1000, 1000, 1000) < 0 || setresuid(1000, 1000, 1000) < 0)
        FAIL("setuid: %s", strerror(errno));
    int made = 0, err = 0;
    pid_t kids[16];
    for (int i = 0; i < 16; i++) {
        pid_t c = fork();
        if (c == 0) {
            pause();
            _exit(0);
        }
        if (c < 0) {
            err = errno;
            break;
        }
        kids[made++] = c;
    }
    for (int i = 0; i < made; i++)
        kill(kids[i], SIGKILL);
    while (wait(0) > 0)
        ;
    if (err != EAGAIN || made > 3)
        FAIL("RLIMIT_NPROC 4: %d forks, then %s", made, strerror(err));
    _exit(0);
}

static void nproc_root(void)
{
    lim(RLIMIT_NPROC, 1);
    pid_t c = fork();
    if (c < 0)
        FAIL("RLIMIT_NPROC held root to it: %s", strerror(errno));
    if (c == 0)
        _exit(0);
    waitpid(c, 0, 0);
    _exit(0);
}

static void as(void)
{
    lim(RLIMIT_AS, 256 << 20);
    void *big = mmap(0, 512 << 20, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (big != MAP_FAILED || errno != ENOMEM)
        FAIL("RLIMIT_AS: a 512 MiB map in 256 MiB");
    char *small = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (small == MAP_FAILED)
        FAIL("RLIMIT_AS: a 1 MiB map: %s", strerror(errno));
    if (mremap(small, 1 << 20, 400 << 20, MREMAP_MAYMOVE) != MAP_FAILED || errno != ENOMEM)
        FAIL("RLIMIT_AS: mremap to 400 MiB");
    if (sbrk(300 << 20) != (void *)-1 || errno != ENOMEM)
        FAIL("RLIMIT_AS: brk by 300 MiB");
    if (sbrk(1 << 20) == (void *)-1)
        FAIL("RLIMIT_AS: brk by 1 MiB: %s", strerror(errno));
    _exit(0);
}

static void data(void)
{
    lim(RLIMIT_DATA, 64 << 20);
    void *w = mmap(0, 128 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (w != MAP_FAILED || errno != ENOMEM)
        FAIL("RLIMIT_DATA: a private writable 128 MiB map in 64 MiB");
    void *s = mmap(0, 128 << 20, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED)
        FAIL("RLIMIT_DATA: a shared map counted: %s", strerror(errno));
    void *r = mmap(0, 128 << 20, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED)
        FAIL("RLIMIT_DATA: a read-only map counted: %s", strerror(errno));
    if (sbrk(100 << 20) != (void *)-1)
        FAIL("RLIMIT_DATA: brk by 100 MiB");
    _exit(0);
}

static void fsize(void)
{
    signal(SIGXFSZ, SIG_IGN);           /* (then EFBIG shows) */
    lim(RLIMIT_FSIZE, 10000);
    char path[] = "/tmp/rlimitXXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        FAIL("mkstemp: %s", strerror(errno));
    unlink(path);
    static char b[20000];
    long n = write(fd, b, sizeof b);
    if (n != 10000)
        FAIL("RLIMIT_FSIZE: a 20000-byte write in 10000 gave %ld", n);
    if (write(fd, b, 1) != -1 || errno != EFBIG)
        FAIL("RLIMIT_FSIZE: a write at the limit not EFBIG");
    if (ftruncate(fd, 20000) != -1 || errno != EFBIG)
        FAIL("RLIMIT_FSIZE: ftruncate past it not EFBIG");
    if (ftruncate(fd, 5000) != 0)
        FAIL("RLIMIT_FSIZE: ftruncate down: %s", strerror(errno));
    if (fallocate(fd, 0, 0, 30000) != -1 || errno != EFBIG)
        FAIL("RLIMIT_FSIZE: fallocate past it not EFBIG");
    signal(SIGXFSZ, SIG_DFL);
    pid_t c = fork();
    if (c == 0) {
        lseek(fd, 0, SEEK_END);
        (void)!write(fd, b, 1);         /* past it: SIGXFSZ (its default: the end) */
        lseek(fd, 20000, SEEK_SET);
        (void)!write(fd, b, 1);
        _exit(0);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFSIGNALED(st) || WTERMSIG(st) != SIGXFSZ)
        FAIL("RLIMIT_FSIZE: no SIGXFSZ (status %#x)", st);
    _exit(0);
}

static long long sysctl_get(const char *path)
{
    char b[32] = { 0 };
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    return n > 0 ? strtoll(b, 0, 10) : -1;
}

static int sysctl_put(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, v, strlen(v)) == (ssize_t)strlen(v) ? 0 : -1;
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

static void nr_open(void)
{
    long was = sysctl_get("/proc/sys/fs/nr_open");
    if (was < 1024)
        FAIL("fs.nr_open: %ld", was);
    if (sysctl_put("/proc/sys/fs/nr_open", "1073741816") == 0 || errno != EINVAL)
        FAIL("fs.nr_open past the table taken (errno %d)", errno);
    if (sysctl_put("/proc/sys/fs/nr_open", "512") < 0)
        FAIL("fs.nr_open 512 (errno %d)", errno);
    struct rlimit rl = { 1024, 1024 };
    if (setrlimit(RLIMIT_NOFILE, &rl) == 0 || errno != EPERM)
        FAIL("RLIMIT_NOFILE past fs.nr_open (errno %d)", errno);
    rl.rlim_cur = rl.rlim_max = 512;
    if (setrlimit(RLIMIT_NOFILE, &rl) < 0)
        FAIL("RLIMIT_NOFILE at fs.nr_open (errno %d)", errno);
    char t[24];
    snprintf(t, sizeof t, "%ld\n", was);
    if (sysctl_put("/proc/sys/fs/nr_open", t) < 0)
        FAIL("fs.nr_open back (errno %d)", errno);
    if (sysctl_put("/proc/sys/fs/file-max", "9223372036854775807") < 0 ||
        sysctl_get("/proc/sys/fs/file-max") != 9223372036854775807LL)
        FAIL("fs.file-max (errno %d)", errno);
    _exit(0);
}

static void sig_status(void)
{
    signal(SIGUSR1, SIG_IGN);
    signal(SIGHUP, (void (*)(int))nr_open);     /* (any function: caught) */
    char b[4096] = { 0 };
    int fd = open("/proc/self/status", O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    if (n <= 0)
        FAIL("status (errno %d)", errno);
    const char *ig = strstr(b, "SigIgn:\t"), *cg = strstr(b, "SigCgt:\t");
    if (!ig || !cg || !strstr(b, "ShdPnd:\t"))
        FAIL("status: no SigIgn, SigCgt or ShdPnd");
    unsigned long long i = strtoull(ig + 8, 0, 16), c = strtoull(cg + 8, 0, 16);
    if (!(i & (1ull << (SIGUSR1 - 1))) || !(c & (1ull << (SIGHUP - 1))) || (c & (1ull << (SIGUSR1 - 1))))
        FAIL("status: SigIgn %llx SigCgt %llx", i, c);
    _exit(0);
}

/* RLIMIT_NICE: a user without CAP_SYS_NICE lowers its nice value down to
   20 - the limit, not below (systemd's setpriority_closest) */
static void nice_lim(void)
{
    lim(RLIMIT_NICE, 30);               /* (down to -10) */
    if (setresgid(1000, 1000, 1000) < 0 || setresuid(1000, 1000, 1000) < 0)
        FAIL("setuid: %s", strerror(errno));
    if (setpriority(PRIO_PROCESS, 0, -10) < 0)
        FAIL("RLIMIT_NICE 30: -10 refused: %s", strerror(errno));
    errno = 0;
    if (getpriority(PRIO_PROCESS, 0) != -10 || errno)
        FAIL("RLIMIT_NICE 30: not -10");
    if (setpriority(PRIO_PROCESS, 0, -11) == 0 || errno != EACCES)
        FAIL("RLIMIT_NICE 30: -11 not EACCES");
    /* (and the realtime I/O class: CAP_SYS_NICE's; best-effort anyone's) */
    if (syscall(SYS_ioprio_set, 1, 0, (1 << 13) | 4) == 0 || errno != EPERM)
        FAIL("ioprio realtime unprivileged: not EPERM");
    if (syscall(SYS_ioprio_set, 1, 0, (2 << 13) | 4) < 0)
        FAIL("ioprio best-effort: %s", strerror(errno));
    _exit(0);
}

/* kernel.threads-max: written back the same, lowered (read back so),
   out of range EINVAL; lowered to 20, forks end in EAGAIN within 20 */
static int tm_write(int v)
{
    int fd = open("/proc/sys/kernel/threads-max", O_WRONLY);
    char t[16];
    int len = snprintf(t, sizeof t, "%d\n", v);
    int r = fd >= 0 && write(fd, t, len) == len ? 0 : -1;
    if (fd >= 0)
        close(fd);
    return r;
}

static int tm_read(void)
{
    char t[16] = { 0 };
    int fd = open("/proc/sys/kernel/threads-max", O_RDONLY);
    if (fd < 0 || read(fd, t, sizeof t - 1) <= 0)
        return -1;
    close(fd);
    return atoi(t);
}

static void threads_max(void)
{
    int m = tm_read();
    if (m < 21)
        FAIL("threads-max: %d", m);
    if (tm_write(m) < 0 || tm_write(m - 1) < 0 || tm_read() != m - 1)
        FAIL("threads-max: lowered by one: %d", tm_read());
    if (tm_write(19) == 0 || errno != EINVAL)
        FAIL("threads-max 19: not EINVAL");
    if (tm_write(20) < 0)
        FAIL("threads-max 20: %s", strerror(errno));
    pid_t kids[24];
    int made = 0, err = 0;
    for (; made < 24; made++) {
        pid_t c = fork();
        if (c == 0) {
            pause();
            _exit(0);
        }
        if (c < 0) {
            err = errno;
            break;
        }
        kids[made] = c;
    }
    tm_write(m);
    for (int i = 0; i < made; i++) {
        kill(kids[i], SIGKILL);
        waitpid(kids[i], 0, 0);
    }
    if (made >= 24 || err != EAGAIN)
        FAIL("threads-max 20: %d forks, then %s", made, strerror(err));
    if (tm_read() != m)
        FAIL("threads-max: not restored");
    _exit(0);
}

/* kernel.pid_max: pids wrap there (to 300; forks until they have), never onto one alive; the
   same in a pid namespace (its 1 never given again); 300 is EINVAL */
static int pm_rw(int v)                 /* v < 0: read */
{
    char t[16] = { 0 };
    int fd = open("/proc/sys/kernel/pid_max", v < 0 ? O_RDONLY : O_WRONLY);
    if (fd < 0)
        return -1;
    int r;
    if (v < 0) {
        r = read(fd, t, sizeof t - 1) > 0 ? atoi(t) : -1;
    } else {
        int len = snprintf(t, sizeof t, "%d\n", v);
        r = write(fd, t, len) == len ? 0 : -1;
    }
    close(fd);
    return r;
}

/* /proc/loadavg's last field (the pid given last) and /proc/stat's
   "processes" (forks since boot) */
static long proc_num(const char *path, const char *key)
{
    char b[4096];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    if (!key) {                         /* (loadavg: the last word) */
        char *sp = strrchr(b, ' ');
        return sp ? atol(sp + 1) : -1;
    }
    char *at = strstr(b, key);
    return at ? atol(at + strlen(key)) : -1;
}

static int wrap_forks(pid_t keep, int top, int never)
{
    int wrapped = 0;
    pid_t last = 0;
    long forks0 = never ? 0 : proc_num("/proc/stat", "\nprocesses "), nforks = 0;
    for (int i = 0, after = 0; i < 700 && after < 20; i++) {
        after += wrapped;
        pid_t c = fork();
        if (c == 0)
            _exit(0);
        if (c < 0)
            return 1;
        waitpid(c, 0, 0);
        if (c >= top || c == keep || c == never)
            return 2;
        if (c < last)
            wrapped = 1;
        last = c;
        nforks++;
        if (!never && proc_num("/proc/loadavg", 0) != c)      /* (not in a namespace: the host's pids) */
            return 4;
    }
    if (!never && proc_num("/proc/stat", "\nprocesses ") < forks0 + nforks)
        return 5;
    return wrapped ? 0 : 3;
}

static void pid_wrap(void)
{
    int was = pm_rw(-1);
    if (was < 301)
        FAIL("pid_max: %d", was);
    errno = 0;
    if (pm_rw(300) == 0 || errno != EINVAL)
        FAIL("pid_max 300: not EINVAL");
    if (pm_rw(400) < 0)
        FAIL("pid_max 400: %s", strerror(errno));
    pid_t keep = fork();
    if (keep == 0) {
        pause();
        _exit(0);
    }
    int r = wrap_forks(keep, 400, 0);
    int rn = -1;
    if (unshare(CLONE_NEWPID) == 0) {
        pid_t init = fork();
        if (init == 0)
            _exit(wrap_forks(0, 400, 1));
        int st;
        waitpid(init, &st, 0);
        rn = WIFEXITED(st) ? WEXITSTATUS(st) : 9;
    }
    pm_rw(was);
    kill(keep, SIGKILL);
    waitpid(keep, 0, 0);
    if (r)
        FAIL("pid_max 400: forks %d (1 failed, 2 past it or onto one alive, 3 no wrap, 4 /proc/loadavg's last pid not the one made, 5 /proc/stat's processes did not count them)", r);
    if (rn)
        FAIL("pid_max 400 in a pid namespace: %d", rn);
    if (pm_rw(-1) != was)
        FAIL("pid_max: not restored");
    _exit(0);
}

static void run(const char *what, void (*f)(void))
{
    pid_t c = fork();
    if (c == 0)
        f();
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        if (!WIFEXITED(st))
            printf("rlimittest: FAIL %s: status %#x\n", what, st);
        bad++;
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    run("nproc", nproc);
    run("nproc root", nproc_root);
    run("as", as);
    run("data", data);
    run("fsize", fsize);
    run("nr_open", nr_open);
    run("status signals", sig_status);
    run("nice", nice_lim);
    run("threads-max", threads_max);
    run("pid_max", pid_wrap);
    if (!bad)
        printf("rlimittest: ok\n");
    return bad != 0;
}
