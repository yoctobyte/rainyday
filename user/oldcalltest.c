/* Rainyday: the file and clock calls only older programs make, by number,
   each where the arch has it: utimes, futimesat and utime set a file's
   times (and refuse bad microseconds); with 32-bit longs also the first
   stat, lstat and fstat, and adjtimex and clock_adjtime with 32-bit time.
   Runs on Linux the same. Prints "oldcalltest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    unlink(file);
    if (!bad)
        printf("oldcalltest: ok\n");
    return bad;
}
