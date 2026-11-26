/* Rainyday on the ESP32-S3 (ticket 0014): the 32-bit program's structures,
   as pxx's crtl uses the calls (its Xtensa table): the time64 calls, and
   the old time32 ones in 32-bit structures (timespec, timeval, rlimit,
   tms: 0014); lseek's signed 32-bit offset; writev's
   8-byte iovec; sysinfo's 64 bytes; wait4's 72-byte rusage; epoll_event's
   16 bytes; statx. Guards after each buffer must stay untouched.
   Build: tools/esp32-hello.sh tests/xtensa/abi32.c */
#define NR_close 9
#define NR_write 13
#define NR_lseek 15
#define NR_epoll_wait 18
#define NR_epoll_ctl 19
#define NR_writev 25
#define NR_clone 116
#define NR_exit 118
#define NR_wait4 121
#define NR_getrusage 190
#define NR_sysinfo 209
#define NR_clock_gettime 245
#define NR_epoll_create1 275
#define NR_openat 288
#define NR_pipe2 311
#define NR_statx 351
#define NR_read 12
#define NR_ioctl 66
#define NR_preadv 317
#define NR_clock_gettime64 403
#define NR_times 154
#define NR_setrlimit 188
#define NR_getrlimit 189
#define NR_gettimeofday 192
#define NR_nanosleep 195
#define NR_pread64 30
#define AT_FDCWD (-100)
#define GUARD 0x5a5a5a5au

static long sc(long n, long a, long b, long c, long d, long e)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    register long a8 __asm__("a8") = e;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5), "r"(a8) : "memory");
    return a2;
}

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    register long a8 __asm__("a8") = e;
    register long a9 __asm__("a9") = f;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5), "r"(a8), "r"(a9) : "memory");
    return a2;
}

static long len(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    return n;
}

static void say(const char *s)
{
    sc(NR_write, 1, (long)s, len(s), 0, 0);
}

static void num(unsigned v)
{
    char d[12];
    int i = 11;
    d[i] = 0;
    do
        d[--i] = (char)('0' + v % 10);
    while ((v /= 10) && i);
    say(d + i);
}

static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        say("abi32: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

static void fill(unsigned *b, int n)
{
    for (int i = 0; i < n; i++)
        b[i] = GUARD;
}

void _start(void)
{
    unsigned b[64];

    /* time: 64-bit timespec through clock_gettime64; the time32 call refused */
    fill(b, 8);
    check(sc(NR_clock_gettime64, 1, (long)b, 0, 0, 0) == 0, "clock_gettime64");
    check(b[1] == 0 && b[3] == 0 && b[2] < 1000000000u && b[4] == GUARD, "timespec64 {sec, nsec}");
    unsigned sec64 = b[0];
    fill(b, 8);
    check(sc(NR_clock_gettime, 1, (long)b, 0, 0, 0) == 0, "clock_gettime (time32)");
    check(b[0] - sec64 < 2 && b[1] < 1000000000u && b[2] == GUARD, "timespec32 {sec, nsec}");
    fill(b, 8);
    check(sc(NR_gettimeofday, (long)b, 0, 0, 0, 0) == 0, "gettimeofday");
    check(b[1] < 1000000u && b[2] == GUARD, "timeval32 {sec, usec}");
    unsigned req[2] = { 0, 30000000 }, rem[3] = { GUARD, GUARD, GUARD }, took[2];
    for (int i = 0; i < 2; i++) {
        sc(NR_gettimeofday, (long)b, 0, 0, 0, 0);
        unsigned t0 = b[0] * 1000u + b[1] / 1000u;
        check(sc(NR_nanosleep, (long)req, (long)rem, 0, 0, 0) == 0, "nanosleep (time32) 30 ms");
        sc(NR_gettimeofday, (long)b, 0, 0, 0, 0);
        took[i] = b[0] * 1000u + b[1] / 1000u - t0;
    }
    check(rem[2] == GUARD, "nanosleep's rem within 8 bytes");
    say("abi32: nanosleep 30 ms took ");
    num(took[0]);
    say(" and ");
    num(took[1]);
    say(" ms\n");
    check(took[0] >= 29 && took[0] < 200 && took[1] >= 29 && took[1] < 200, "nanosleep slept 30 ms, twice");
    /* (the first after boot was 600-1100 ms late: ticks counted from
       reset, the clock from clock_init, 0014) */
    /* getrlimit/setrlimit: two longs; RLIM_INFINITY is ~0 in 32 bits */
    fill(b, 8);
    check(sc(NR_getrlimit, 7, (long)b, 0, 0, 0) == 0 && b[2] == GUARD, "getrlimit NOFILE: 8 bytes");
    unsigned lim[2] = { 20, b[1] };
    check(sc(NR_setrlimit, 7, (long)lim, 0, 0, 0) == 0, "setrlimit NOFILE 20");
    fill(b, 8);
    sc(NR_getrlimit, 7, (long)b, 0, 0, 0);
    check(b[0] == 20 && b[1] == lim[1], "getrlimit reads back 20");
    fill(b, 8);
    check(sc(NR_getrlimit, 2, (long)b, 0, 0, 0) == 0 && b[1] == 0xFFFFFFFFu && b[2] == GUARD,
          "getrlimit DATA: infinity as ~0");
    /* times: four clock_t of 4 bytes */
    fill(b, 8);
    check(sc(NR_times, (long)b, 0, 0, 0, 0) >= 0 && b[4] == GUARD && b[0] != GUARD, "times: 16 bytes");

    /* lseek: a negative offset from the current position */
    long fd = sc(NR_openat, AT_FDCWD, (long)"/init", 0, 0, 0);
    check(fd >= 0, "open /init");
    check(sc(NR_lseek, fd, 100, 0, 0, 0) == 100, "lseek SEEK_SET");
    check(sc(NR_lseek, fd, -40, 1, 0, 0) == 60, "lseek SEEK_CUR -40");

    /* statx: the size of /init */
    fill(b, 64);
    check(sc(NR_statx, AT_FDCWD, (long)"/init", 0, 0x200, (long)b) == 0, "statx");
    long size = sc(NR_lseek, fd, 0, 2, 0, 0);
    check(b[10] == (unsigned)size && b[11] == 0, "statx stx_size");
    /* preadv: (fd, iov, count, pos_lo, pos_hi) */
    char x[8], y[8];
    sc(NR_lseek, fd, 16, 0, 0, 0);
    sc(NR_read, fd, (long)x, 8, 0, 0);
    unsigned v1[2] = { (unsigned)y, 8 };
    check(sc(NR_preadv, fd, (long)v1, 1, 16, 0) == 8, "preadv at 16");
    int same = 1;
    for (int i = 0; i < 8; i++)
        same &= x[i] == y[i];
    check(same, "preadv's bytes are read's");
    check(sc(NR_preadv, fd, (long)v1, 1, 16, 1) == 0, "preadv at 4 GiB + 16: past the end");
    /* pread64: (fd, buf, count, -, pos_lo, pos_hi): the pair in an even pair of arguments */
    for (int i = 0; i < 8; i++)
        y[i] = 0;
    check(sc6(NR_pread64, fd, (long)y, 8, 0x7777, 16, 0) == 8, "pread64 at 16");
    same = 1;
    for (int i = 0; i < 8; i++)
        same &= x[i] == y[i];
    check(same, "pread64's bytes are read's");
    check(sc6(NR_pread64, fd, (long)y, 8, 16, 16, 1) == 0, "pread64 at 4 GiB + 16: past the end");
    sc(NR_close, fd, 0, 0, 0, 0);

    /* writev: two 8-byte iovecs */
    const char *p1 = "abi32: writev ", *p2 = "joins two parts\n";
    unsigned iov[4] = { (unsigned)p1, (unsigned)len(p1), (unsigned)p2, (unsigned)len(p2) };
    check(sc(NR_writev, 1, (long)iov, 2, 0, 0) == len(p1) + len(p2), "writev");

    /* sysinfo: 64 bytes, procs at 40, mem_unit at 52 */
    fill(b, 20);
    check(sc(NR_sysinfo, (long)b, 0, 0, 0, 0) == 0, "sysinfo");
    check(b[4] != 0 && b[4] != GUARD, "sysinfo totalram");
    check((b[10] & 0xffff) >= 1, "sysinfo procs");
    check(b[13] == 1, "sysinfo mem_unit");
    check(b[16] == GUARD, "sysinfo stays in 64 bytes");

    /* wait4 with a rusage: 72 bytes */
    long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0, 0);   /* CLONE_VM|CLONE_VFORK|SIGCHLD */
    if (pid == 0)
        sc(NR_exit, 3, 0, 0, 0, 0);
    int status = 0;
    fill(b, 20);
    check(sc(NR_wait4, pid, (long)&status, 0, (long)b, 0) == pid, "wait4");
    check(((status >> 8) & 255) == 3, "the child's status");
    check(b[1] < 1000000u && b[3] < 1000000u, "rusage timevals (32-bit)");
    check(b[18] == GUARD, "rusage stays in 72 bytes");
    fill(b, 20);
    check(sc(NR_getrusage, 0, (long)b, 0, 0, 0) == 0 && b[18] == GUARD, "getrusage in 72 bytes");

    /* epoll: 16-byte events, data at offset 8 */
    int pfd[2];
    check(sc(NR_pipe2, (long)pfd, 0, 0, 0, 0) == 0, "pipe2");
    long ep = sc(NR_epoll_create1, 0, 0, 0, 0, 0);
    check(ep >= 0, "epoll_create1");
    unsigned ev[4] = { 1, 0, 0x55667788, 0x11223344 };  /* EPOLLIN, pad, data */
    check(sc(NR_epoll_ctl, ep, 1, pfd[0], (long)ev, 0) == 0, "epoll_ctl ADD");
    sc(NR_write, pfd[1], (long)"x", 1, 0, 0);
    fill(b, 12);
    check(sc(NR_epoll_wait, ep, (long)b, 2, 0, 0) == 1, "epoll_wait");
    check(b[0] == 1 && b[2] == 0x55667788 && b[3] == 0x11223344, "epoll_event {events, pad, data}");
    check(b[4] == GUARD, "one event: 16 bytes");

    /* the console's ioctls, Xtensa's numbers */
    fill(b, 16);
    check(sc(NR_ioctl, 0, 0x5401, (long)b, 0, 0) == 0, "TCGETS");
    check((b[3] & 2) != 0, "termios c_lflag has ICANON");
    fill(b, 4);
    check(sc(NR_ioctl, 0, 0x80087468, (long)b, 0, 0) == 0 && b[2] == GUARD, "TIOCGWINSZ (8 bytes)");
    sc(128, 0, 0, 0, 0, 0);                             /* setsid (EPERM if it leads one) */
    check(sc(NR_ioctl, 0, 0x540E, 0, 0, 0) == 0, "TIOCSCTTY: the console is its terminal");
    fill(b, 4);
    check(sc(NR_ioctl, 0, 0x80047477, (long)b, 0, 0) == 0 && (long)b[0] == sc(149, 0, 0, 0, 0, 0),
          "TIOCGPGRP: its process group");
    int one = 1;
    check(sc(NR_ioctl, pfd[0], 0x4004667E, (long)&one, 0, 0) == 0, "FIONBIO");
    check(sc(NR_read, pfd[0], (long)b, 4, 0, 0) == 1, "read the byte");
    check(sc(NR_read, pfd[0], (long)b, 4, 0, 0) == -11, "then EAGAIN (non-blocking)");
    check(sc(NR_ioctl, 0, 0x5413, (long)b, 0, 0) == -25, "x86's TIOCGWINSZ number: ENOTTY");

    say(bad ? "abi32: FAILED\n" : "abi32: ok\n");
    sc(NR_exit, 0, 0, 0, 0, 0);
}
