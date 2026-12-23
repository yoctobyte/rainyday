/* Rainyday: random numbers. getrandom and its flags, /dev/urandom and
   /dev/random (also written to), outputs that differ and look uniform,
   AT_RANDOM differing between programs, /proc/sys/kernel/random's boot_id
   (fixed) and uuid (new each read). "randtest show" prints a sample and
   the boot id, to compare across boots. Prints "randtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/random.h>
#include <sys/auxv.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/time.h>
#include <time.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("randtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int read_line(const char *path, char *buf, int n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, buf, n - 1);
    close(fd);
    buf[k > 0 ? k : 0] = 0;
    return k;
}

static int is_uuid4(const char *s)
{
    if (strlen(s) != 37 || s[36] != '\n')
        return 0;
    for (int i = 0; i < 36; i++) {
        int dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !strchr("0123456789abcdef", s[i]))
            return 0;
    }
    return s[14] == '4' && strchr("89ab", s[19]);
}

static void nothing(int sig) { (void)sig; }

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "aux") == 0) {
        const unsigned char *r = (const unsigned char *)getauxval(AT_RANDOM);
        for (int i = 0; i < 16; i++)
            printf("%02x", r[i]);
        printf("\n");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "show") == 0) {
        unsigned char b[8];
        char id[64];
        if (getrandom(b, sizeof b, 0) != sizeof b)
            return 1;
        read_line("/proc/sys/kernel/random/boot_id", id, sizeof id);
        printf("randtest: sample %02x%02x%02x%02x%02x%02x%02x%02x boot_id %s", b[0], b[1], b[2], b[3],
               b[4], b[5], b[6], b[7], id);
        return 0;
    }

    unsigned char a[64], b[64];
    check("getrandom", getrandom(a, sizeof a, 0) == sizeof a);
    check("again", getrandom(b, sizeof b, GRND_NONBLOCK) == sizeof b && memcmp(a, b, sizeof a) != 0);
    check("insecure", getrandom(b, sizeof b, GRND_INSECURE) == sizeof b);
    check("random", getrandom(b, sizeof b, GRND_RANDOM) == sizeof b);
    check("bad flags", getrandom(b, sizeof b, 8) == -1 && errno == EINVAL);
    check("random and insecure", getrandom(b, sizeof b, GRND_RANDOM | GRND_INSECURE) == -1 && errno == EINVAL);
    check("zero", getrandom(b, 0, 0) == 0);
    check("fault", syscall(SYS_getrandom, (void *)8, 16, 0) == -1 && errno == EFAULT);

    /* a megabyte: every byte value about as often as the others, and
       about half the bits set */
    enum { N = 1 << 20 };
    unsigned char *m = malloc(N);
    size_t got = 0;
    while (got < N) {
        ssize_t k = getrandom(m + got, N - got, 0);
        if (k <= 0)
            break;
        got += (size_t)k;
    }
    check("megabyte", got == N);
    long count[256] = { 0 }, bits = 0;
    for (int i = 0; i < N; i++) {
        count[m[i]]++;
        bits += __builtin_popcount(m[i]);
    }
    double chi = 0, e = N / 256.0;
    for (int i = 0; i < 256; i++)
        chi += (count[i] - e) * (count[i] - e) / e;
    check("uniform", chi > 150 && chi < 380);     /* 255 degrees of freedom */
    check("bits", labs(bits - 4L * N) < 20000);
    free(m);

    int fd = open("/dev/urandom", O_RDONLY);
    check("urandom", fd >= 0 && read(fd, a, sizeof a) == sizeof a && memcmp(a, b, sizeof a) != 0);
    close(fd);
    fd = open("/dev/random", O_RDWR);
    check("random write", fd >= 0 && write(fd, "some entropy", 12) == 12 && read(fd, a, 16) == 16);
    close(fd);

    char id1[64], id2[64], u1[64], u2[64];
    check("boot_id", read_line("/proc/sys/kernel/random/boot_id", id1, sizeof id1) > 0 &&
                     read_line("/proc/sys/kernel/random/boot_id", id2, sizeof id2) > 0 &&
                     is_uuid4(id1) && strcmp(id1, id2) == 0);
    check("uuid", read_line("/proc/sys/kernel/random/uuid", u1, sizeof u1) > 0 &&
                  read_line("/proc/sys/kernel/random/uuid", u2, sizeof u2) > 0 && is_uuid4(u1) &&
                  is_uuid4(u2) && strcmp(u1, u2) != 0);
    check("entropy_avail", read_line("/proc/sys/kernel/random/entropy_avail", u1, sizeof u1) > 0 &&
                           atoi(u1) > 0);

    /* a saved seed credited (seedrng, systemd-random-seed): root's alone */
    struct { int bits, size; unsigned char b[32]; } seed = { 256, 32, "a seed" };
    int rf = open("/dev/urandom", O_RDWR), avail = 0;
    check("RNDGETENTCNT", ioctl(rf, RNDGETENTCNT, &avail) == 0 && avail > 0 && avail <= 256);
    check("RNDADDENTROPY", ioctl(rf, RNDADDENTROPY, &seed) == 0 && ioctl(rf, RNDRESEEDCRNG) == 0);
    seed.bits = -1;
    check("RNDADDENTROPY of less than nothing", ioctl(rf, RNDADDENTROPY, &seed) == -1 && errno == EINVAL);
    check("RNDADDENTROPY from nowhere", ioctl(rf, RNDADDENTROPY, 8UL) == -1 && errno == EFAULT);
    check("another request", ioctl(rf, 0x5401) == -1 && errno == ENOTTY);
    pid_t low = fork();
    if (low == 0) {
        seed.bits = 256;
        _exit(setuid(1000) < 0 || ioctl(rf, RNDADDENTROPY, &seed) != -1 || errno != EPERM ||
              ioctl(rf, RNDRESEEDCRNG) != -1 || errno != EPERM);
    }
    int lst = -1;
    waitpid(low, &lst, 0);
    check("RNDADDENTROPY not root", lst == 0);
    close(rf);

    /* AT_RANDOM: different in each program */
    char out[2][64];
    for (int i = 0; i < 2; i++) {
        int pfd[2];
        if (pipe(pfd) < 0)
            return 1;
        pid_t pid = fork();
        if (pid == 0) {
            dup2(pfd[1], 1);
            execl("/proc/self/exe", "randtest", "aux", (char *)0);
            _exit(127);
        }
        close(pfd[1]);
        int k = 0, r;                   /* (to the end: a C library may write it in pieces) */
        while (k < (int)sizeof out[i] - 1 && (r = (int)read(pfd[0], out[i] + k, sizeof out[i] - 1 - (size_t)k)) > 0)
            k += r;
        out[i][k] = 0;
        close(pfd[0]);
        waitpid(pid, 0, 0);
    }
    check("at_random", strlen(out[0]) == 33 && strcmp(out[0], out[1]) != 0 &&
                       strncmp(out[0], "676962", 6) != 0);

    /* a long getrandom stops at a signal, with what it made: 1 GiB takes
       seconds, and under the one kernel lock nothing else ran (0055) */
    size_t huge = 1UL << 30;
    char *hm = mmap(0, huge, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (hm != MAP_FAILED) {
        struct sigaction sa = { .sa_handler = nothing };
        sigaction(SIGALRM, &sa, 0);
        struct itimerval it = { { 0, 0 }, { 0, 50000 } };
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        setitimer(ITIMER_REAL, &it, 0);
        long r = getrandom(hm, huge, 0);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double s = (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        check("getrandom stops at a signal", r > 0 && (size_t)r < huge && s < 1.0);
        munmap(hm, huge);
    }

    if (!bad)
        printf("randtest: ok\n");
    return bad;
}
