/* Rainyday: the file and clock calls only older programs make, by number,
   each where the arch has it: utimes, futimesat and utime set a file's
   times (and refuse bad microseconds); with 32-bit longs also the first
   stat, lstat and fstat, and adjtimex and clock_adjtime with 32-bit time; on i386 and ARM the 16-bit ids and
   Linux's first signal calls.
   Runs on Linux the same. Prints "oldcalltest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("oldcalltest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static const char *file = "/tmp/oldcall";

#if defined __i386__ || defined __ARM_EABI__
/* Linux's first calls, by number: 16-bit ids, one word of signals, and i386's own */
static volatile int came;
static void on(int sig) { came += sig; }
static void oldest(int fd)
{
    struct stat s;
    uint16_t g[40], r, e, v;
    uint32_t m, o, act[4], was[4];
    check("getuid16", syscall(24) == 0 && syscall(49) == 0 && syscall(47) == 0 && syscall(50) == 0);
    check("fchown16", syscall(95, fd, 0x12345, 70) == 0 && fstat(fd, &s) == 0 && s.st_uid == 0x2345 && s.st_gid == 70);
    check("chown16: -1", syscall(182, file, 0xFFFF, 71) == 0 && fstat(fd, &s) == 0 && s.st_uid == 0x2345 && s.st_gid == 71);
    check("lchown16", syscall(16, file, 0, 0) == 0 && fstat(fd, &s) == 0 && s.st_uid == 0 && s.st_gid == 0);
    g[0] = 5, g[1] = 600;
    check("setgroups16", syscall(81, 2, g) == 0 && syscall(80, 0, 0) == 2);
    memset(g, 0, sizeof g);
    check("getgroups16", syscall(80, 40, g) == 2 && g[0] == 5 && g[1] == 600 && g[2] == 0);
    check("getgroups16: little room", syscall(80, 1, g) == -1 && errno == EINVAL);
    check("setresuid16", syscall(164, 0xFFFF, 1000, 0xFFFF) == 0 && syscall(165, &r, &e, &v) == 0 && r == 0 && e == 1000 && v == 0);
    check("setreuid16", syscall(70, 0xFFFF, 0) == 0 && syscall(49) == 0);
    check("setresgid16", syscall(170, 7, 8, 9) == 0 && syscall(171, &r, &e, &v) == 0 && r == 7 && e == 8 && v == 9);
    check("setregid16", syscall(71, 0, 0) == 0 && syscall(47) == 0 && syscall(50) == 0);
    check("setfsuid16", syscall(138, 1000) == 0 && syscall(138, 0) == 1000);
    check("a large id", syscall(SYS_setresgid32, 70000, 70000, 0) == 0 && syscall(47) == 65534 && syscall(SYS_setresgid32, 0, 0, 0) == 0);
    /* signals */
    sigset_t all;
    sigemptyset(&all);
    sigaddset(&all, SIGUSR1);
    sigaddset(&all, 40);
    sigprocmask(SIG_SETMASK, &all, 0);
    m = 1u << (SIGUSR2 - 1);
    check("sigprocmask", syscall(126, SIG_BLOCK, &m, &o) == 0 && o == 1u << (SIGUSR1 - 1));
    check("sigprocmask: set", syscall(126, SIG_SETMASK, &m, &o) == 0 && o == (1u << (SIGUSR1 - 1) | m) && sigprocmask(0, 0, &all) == 0 &&
                              sigismember(&all, 40) && sigismember(&all, SIGUSR2) && !sigismember(&all, SIGUSR1));
    check("sigprocmask: bad", syscall(126, 9, &m, &o) == -1 && errno == EINVAL);
    memset(act, 0, sizeof act);
    act[0] = (uint32_t)(uintptr_t)on;
    act[1] = 1u << (SIGHUP - 1);
#ifdef __ARM_EABI__
    signal(SIGUSR2, on);                /* (its libc's way back) */
    syscall(67, SIGUSR2, 0, act);
    act[1] = 1u << (SIGHUP - 1);
#endif
    check("sigaction", syscall(67, SIGUSR2, act, was) == 0 && syscall(67, SIGUSR2, 0, was) == 0 && was[0] == act[0] && was[1] == act[1]);
    raise(SIGUSR2);
    o = 0;
    check("sigpending", came == 0 && syscall(73, &o) == 0 && o == m);
    check("sigsuspend", syscall(72, 0, 0, 0) == -1 && errno == EINTR && came == SIGUSR2);
    sigemptyset(&all);
    sigprocmask(SIG_SETMASK, &all, 0);
    struct { int16_t type, whence; int32_t start, len, pid; } l = { F_WRLCK, 0, 0, 0, 0 };
    check("fcntl", syscall(55, fd, 5 /* F_GETLK */, &l) == 0 && l.type == F_UNLCK && syscall(55, fd, 12, &l) == -1 && errno == EINVAL);
    check("nice", syscall(34, 3) == 0 && getpriority(0, 0) == 3 && syscall(34, -100) == 0 && getpriority(0, 0) == -20 &&
                  setpriority(0, 0, 0) == 0);
#ifdef __i386__
    int old = came;
    check("signal", syscall(48, SIGUSR1, on) == 0 && raise(SIGUSR1) == 0 && came == old + SIGUSR1 && syscall(48, SIGUSR1, 0) == 0);
    check("ssetmask", (syscall(69, m) == -1 && errno == ENOSYS) ||  /* (a Linux built without) */
                      (syscall(69, 0) == (long)m && syscall(69, m) == 0 && syscall(68) == (long)m && syscall(69, 0) == (long)m));
    check("getrlimit", syscall(76, 6, was) == 0 && was[0] <= 0x7FFFFFFF);
    int32_t tv[2] = { 0, 20000 };
    uint32_t sel[5] = { 0, 0, 0, 0, (uint32_t)(uintptr_t)tv };
    check("select", syscall(82, sel) == 0 && tv[0] == 0 && tv[1] == 0);
    int32_t now = (int32_t)time(0);
    check("stime", syscall(25, &now) == 0 && llabs((long long)time(0) - now) < 3);
#endif
}
#endif

static int times_are(long a, long ans, long m, long mns)
{
    struct stat s;
    return stat(file, &s) == 0 && s.st_atim.tv_sec == a && s.st_atim.tv_nsec == ans &&
           s.st_mtim.tv_sec == m && s.st_mtim.tv_nsec == mns;
}

int main(void)
{
    int fd = open(file, O_RDWR | O_CREAT | O_TRUNC, 0640);
    check("made", fd >= 0 && write(fd, "12345", 5) == 5);
    long tv[4] = { 1000, 5, 2000, 999999 };
    (void)tv;
#ifdef __NR_utimes
    check("utimes", syscall(__NR_utimes, file, tv) == 0 && times_are(1000, 5000, 2000, 999999000));
    long wrong[4] = { 1, 1000000, 2, 0 };
    check("utimes: bad", syscall(__NR_utimes, file, wrong) == -1 && errno == EINVAL && times_are(1000, 5000, 2000, 999999000));
    check("utimes: no file", syscall(__NR_utimes, "/tmp/oldcall-not", tv) == -1 && errno == ENOENT);
    struct stat s;
    check("utimes: now", syscall(__NR_utimes, file, 0) == 0 && stat(file, &s) == 0 && llabs((long long)s.st_mtime - time(0)) < 5);
#endif
#ifdef __NR_futimesat
    tv[0] = 3000;
    check("futimesat", syscall(__NR_futimesat, AT_FDCWD, file, tv) == 0 && times_are(3000, 5000, 2000, 999999000));
    tv[0] = 3001;
    check("futimesat: descriptor", syscall(__NR_futimesat, fd, 0, tv) == 0 && times_are(3001, 5000, 2000, 999999000));
#endif
#ifdef __NR_utime
    long ut[2] = { 4000, 5000 };
    check("utime", syscall(__NR_utime, file, ut) == 0 && times_are(4000, 0, 5000, 0));
#endif
#if __SIZEOF_LONG__ == 4 && defined __NR_stat
    struct timespec ts[2] = { { 4000, 0 }, { 5000, 7 } };
    futimens(fd, ts);
    struct {
#ifdef __mips__
        uint32_t dev, pad0[3], ino, mode, nlink, uid, gid, rdev, pad1[2], size, pad2, at, atn, mt, mtn, ct, ctn, blksize, blocks, pad3[14];
#else
        uint32_t dev, ino;
        uint16_t mode, nlink, uid, gid;
        uint32_t rdev, size, blksize, blocks, at, atn, mt, mtn, ct, ctn, pad[2];
#endif
        uint32_t past;
    } o;
    struct stat n;
    stat(file, &n);
    static const int nr[] = { __NR_stat, __NR_lstat, __NR_fstat };
    for (int i = 0; i < 3; i++) {
        memset(&o, 0x5A, sizeof o);
        long r = syscall(nr[i], i == 2 ? (long)fd : (long)file, &o);
        check(i == 0 ? "stat" : i == 1 ? "lstat" : "fstat",
              r == 0 && o.ino == n.st_ino && o.mode == n.st_mode && o.nlink == 1 && o.size == 5 && o.at == 4000 &&
              o.mt == 5000 && o.mtn == 7 && o.blksize == (uint32_t)n.st_blksize && o.past == 0x5A5A5A5A);
    }
    check("large", ftruncate64(fd, 3LL << 30) == 0 && syscall(__NR_fstat, fd, &o) == -1 && errno == EOVERFLOW);
#endif
#if __SIZEOF_LONG__ == 4 && defined __NR_adjtimex
    int32_t tx[33];
    memset(tx, 0, sizeof tx);
    tx[32] = 0x5A5A5A5A;
    long r = syscall(__NR_adjtimex, tx);
    check("adjtimex", r >= 0 && r <= 5 && tx[8] == 500 << 16 && tx[11] == 10000 && llabs((long long)tx[9] - time(0)) < 5 &&
                      tx[32] == 0x5A5A5A5A);
    memset(tx, 0, sizeof tx);
    check("clock_adjtime", syscall(__NR_clock_adjtime, CLOCK_REALTIME, tx) >= 0 && tx[11] == 10000);
    memset(tx, 0, sizeof tx);
    tx[0] = 2;                          /* ADJ_FREQUENCY */
    tx[2] = -(3 << 16);
    check("frequency", syscall(__NR_adjtimex, tx) >= 0 && tx[2] == -(3 << 16));
    memset(tx, 0, sizeof tx);
    tx[0] = 2;
    check("frequency back", syscall(__NR_adjtimex, tx) >= 0 && tx[2] == 0);
    check("bad address", syscall(__NR_adjtimex, 8) == -1 && errno == EFAULT);
#endif
#if defined __i386__ || defined __ARM_EABI__
    oldest(fd);
#endif
#ifdef SYS_getdents
    /* the first getdents: records of longs; numbers of files that fit one */
    int d = open("/proc/self/fd", O_RDONLY | O_DIRECTORY);
    char ents[2048];
    int n1 = (int)syscall(SYS_getdents, d, ents, sizeof ents), dots = 0, named = 0, wrong_ino = 0;
    for (int at = 0; at < n1;) {
        struct ent { unsigned long ino, off; unsigned short len; char name[]; } *e = (void *)(ents + at);
        struct stat s1;
        char path1[300];
        snprintf(path1, sizeof path1, "/proc/self/fd/%s", e->name);
        dots += !strcmp(e->name, ".") || !strcmp(e->name, "..");
        if (e->name[0] >= '0' && e->name[0] <= '9') {
            named++;
            wrong_ino += lstat(path1, &s1) != 0 || s1.st_ino != e->ino || ents[at + e->len - 1] != 10;    /* DT_LNK */
        }
        if (!e->len)
            break;
        at += e->len;
    }
    check("getdents", n1 > 0 && dots == 2 && named >= 4 && wrong_ino == 0);
    close(d);
#endif
#if __SIZEOF_LONG__ == 8 || defined __i386__ || defined __ARM_EABI__ || defined __mips__
    long left[2] = { 5, 0 };            /* what is left of a timeout is told */
    int two[2];
    check("pipe", pipe(two) == 0 && write(two[1], "x", 1) == 1);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(two[0], &set);
    check("pselect6: left", syscall(SYS_pselect6, two[0] + 1, &set, 0, 0, left, 0) == 1 && left[0] == 4 && left[1] > 0);
    left[0] = 0, left[1] = 30000000;
    check("ppoll: none left", syscall(SYS_ppoll, 0, 0, left, 0, 8) == 0 && left[0] == 0 && left[1] == 0);
    close(two[0]);
    close(two[1]);
#endif
    char cpus[8];
    check("sched_getaffinity: a word", syscall(__NR_sched_getaffinity, 0, sizeof(long), cpus) == sizeof(long) &&
                                       syscall(__NR_sched_getaffinity, 0, 1, cpus) == -1 && errno == EINVAL);
    unlink(file);
    if (!bad)
        printf("oldcalltest: ok\n");
    return bad;
}
