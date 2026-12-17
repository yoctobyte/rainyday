/* Rainyday: a hostile NOT (ticket 0160). Three NT children make random
   NT calls (random numbers and arguments) and raise exceptions now and
   then (ud2, int3, int 0x2d, a divide by zero, a bad address); this
   program holds /dev/rulsw and answers each request at random:
     DONE with a random status; CONTINUE or SETCTX from a context of
     random bytes written into the child (process_vm_writev), or from a
     bad address; GETCTX into the child or a bad address; THREAD (at most
     32 in all) from such a context; LINUX with a harmless call (getpid,
     gettid, sched_yield, munmap of nothing, mmap, madvise, close of an
     unused number) or one that may not be delegated; INTERRUPT of a
     random thread; replies with a wrong tag, twice, or garbage of any
     length; a child killed while it waits; /dev/rulsw closed and opened
     again (every waiter failed).
   Children that die are started again. At the end every child must be
   gone (killed and reaped within 10 s): one that cannot be reaped is a
   finding, as is a kernel that stops answering. Root, no NOT running.
   Prints "rulswfuzz: ok (N requests)".
       rulswfuzz [SECS [SEED]] (default 20, the time: printed) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <rainyday/rulsw.h>

#define NCH 3
#define AREA 0x10000000UL               /* each child's buffer for contexts, the same address in all */
#define AREASZ 0x10000

static uint64_t rs;
static uint64_t rnd(void)
{
    rs ^= rs >> 12, rs ^= rs << 25, rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1DULL;
}

/* ---- the children: no system call but NT ones after the prctl ---- */

static uint64_t nt_call(uint64_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    register uint64_t r10 __asm__("r10") = a;
    register uint64_t rdx __asm__("rdx") = b;
    register uint64_t r8 __asm__("r8") = c;
    register uint64_t r9 __asm__("r9") = d;
    uint64_t rax = nr;
    __asm__ volatile("syscall" : "+a"(rax), "+r"(r10), "+r"(rdx), "+r"(r8), "+r"(r9) :: "rcx", "r11", "memory");
    return rax;
}

static void __attribute__((noreturn)) child(int dev, uint64_t seed)
{
    close(dev);
    if (mmap((void *)AREA, AREASZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) ==
        MAP_FAILED)
        _exit(98);
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) != 0)
        _exit(99);
    uint64_t x = seed | 1;
    for (;;) {
        x ^= x >> 12, x ^= x << 25, x ^= x >> 27;
        uint64_t r = x * 0x2545F4914F6CDD1DULL;
        switch (r % 64) {
        case 0: __asm__ volatile("ud2"); break;
        case 1: __asm__ volatile("int3"); break;
        case 2: __asm__ volatile("mov $1, %%eax\n\tint $0x2d\n\tint3" ::: "rax", "rcx", "rdx", "memory"); break;
        case 3: { volatile int z = 0; volatile int q = 1 / z; (void)q; break; }
        case 4: *(volatile int *)(uintptr_t)(r >> 16 | 1) = 1; break;
        default: {
            uint64_t nr = r % 4 ? (r >> 8) % 0x800 : r >> 8;
            nt_call(nr, r * 3, r * 5, AREA + (r >> 20) % AREASZ, r * 7);
        }
        }
    }
}

/* ---- the hostile server ---- */

static pid_t kids[NCH];
static int dev;
static uint8_t ctxbuf[0x4D0];
static int threads;
static int hist[16], nhist;             /* the last answers' kinds (case numbers) */
static char logl[64][96];
static int nlog;
#define LOG(...) snprintf(logl[nlog++ % 64], 96, __VA_ARGS__)

static int open_dev(void)
{
    int d = -1;
    /* (EBUSY a moment: a child just forked holds the old one until its close) */
    for (int i = 0; i < 100 && (d = open("/dev/rulsw", O_RDWR | O_NONBLOCK)) < 0 && errno == EBUSY; i++)
        usleep(10000);
    if (d < 0)
        printf("rulswfuzz: FAIL open /dev/rulsw (errno %d)\n", errno);
    return d;
}

static void start(int i, uint64_t seed)
{
    pid_t p = fork();
    if (p == 0)
        child(dev, seed + (uint64_t)i * 7919);
    kids[i] = p;
}

static void put_ctx(int pid)
{
    for (unsigned i = 0; i < sizeof ctxbuf; i += 8)
        *(uint64_t *)(ctxbuf + i) = rnd();
    if (rnd() % 2) {
        *(uint32_t *)(ctxbuf + 0x30) = 0x10000F;        /* CONTEXT_AMD64 | FULL, most of the time */
        *(uint64_t *)(ctxbuf + 0xF8) = rnd() % 4 ? (uint64_t)(uintptr_t)child : rnd();      /* rip */
        *(uint64_t *)(ctxbuf + 0x98) = AREA + AREASZ - 0x100;                                /* rsp */
    }
    struct iovec l = { ctxbuf, sizeof ctxbuf }, r = { (void *)AREA, sizeof ctxbuf };
    syscall(SYS_process_vm_writev, pid, &l, 1, &r, 1, 0);
}

static void answer(const struct rulsw_req *q)
{
    struct rulsw_rep r;
    memset(&r, 0, sizeof r);
    r.magic = RULSW_MAGIC;
    r.tag = q->tag;
    uint64_t bad = rnd() % 2 ? rnd() : 0xFFFF800000000000ULL;
    int kind = (int)(rnd() % 16);
    hist[nhist++ % 16] = kind * 1000 + (int)(q->nr & 0x7FF) % 1000;
    switch (kind) {
    case 0:
        r.kind = RULSW_CONTINUE;
        if (rnd() % 3)
            put_ctx(q->tid);
        r.a[0] = rnd() % 3 ? AREA : bad;
        break;
    case 1:
        r.kind = RULSW_GETCTX;
        r.a[0] = rnd() % 3 ? AREA : bad;
        break;
    case 2:
        r.kind = RULSW_SETCTX;
        if (rnd() % 3)
            put_ctx(q->tid);
        r.a[0] = rnd() % 3 ? AREA : bad;
        break;
    case 3:
        if (threads >= 32)
            goto done;
        threads++;
        put_ctx(q->tid);
        r.kind = RULSW_THREAD;
        r.a[0] = AREA;
        r.a[1] = rnd();
        break;
    case 4: {
        static const uint64_t ok[] = { 39, 186, 24, 11, 9, 28, 3 };      /* getpid gettid sched_yield munmap mmap madvise close */
        static const uint64_t no[] = { 15, 56, 57, 58, 59, 60, 231, 322, 435 };
        r.kind = RULSW_LINUX;
        r.nr = rnd() % 4 ? ok[rnd() % 7] : no[rnd() % 9];
        for (int i = 0; i < 6; i++)
            r.a[i] = rnd() % 2 ? rnd() % 4096 : rnd();
        if (r.nr == 11 || r.nr == 28)
            r.a[0] = AREA + AREASZ + (rnd() % 16) * 4096;         /* (past the area: nothing, or the child's own) */
        if (r.nr == 9)
            r.a[0] = 0, r.a[1] = 4096, r.a[2] = 3, r.a[3] = 0x22, r.a[4] = (uint64_t)-1, r.a[5] = 0;
        if (r.nr == 3)
            r.a[0] = 900 + rnd() % 100;
        if (r.nr == 60 || r.nr == 231)
            r.a[0] = 0;
        break;
    }
    case 5:
        r.kind = RULSW_INTERRUPT;
        r.tag = (uint64_t)(rnd() % 3 ? q->tid : (int)rnd());
        (void)!write(dev, &r, sizeof r);
        r.tag = q->tag;
        goto done;                      /* (and the call still answered) */
    case 6:
        r.tag ^= 1 + rnd() % 8;         /* nobody's, or another's */
        r.kind = RULSW_DONE;
        (void)!write(dev, &r, sizeof r);
        r.tag = q->tag;
        goto done;
    case 7: {
        uint8_t g[300];
        for (unsigned i = 0; i < sizeof g; i++)
            g[i] = (uint8_t)rnd();
        if (rnd() % 2)
            memcpy(g, &r, 16);          /* (the right magic and tag, a random kind) */
        (void)!write(dev, g, rnd() % sizeof g);
        goto done;
    }
    default:
    done:
        r.kind = RULSW_DONE;
        r.status = rnd() % 2 ? 0 : rnd();
        break;
    }
    long wr = write(dev, &r, sizeof r);
    LOG("ans tag %llx kind %u -> %ld/%d", (unsigned long long)r.tag, r.kind, wr, wr < 0 ? errno : 0);
    if (rnd() % 32 == 0)
        (void)!write(dev, &r, sizeof r);        /* twice */
}

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 20;
    uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : (uint64_t)time(0);
    printf("rulswfuzz: seed %llu\n", (unsigned long long)seed);
    rs = seed * 0x9E3779B97F4A7C15ULL + 1;
    signal(SIGPIPE, SIG_IGN);
    if ((dev = open_dev()) < 0)
        return 1;
    for (int i = 0; i < NCH; i++)
        start(i, seed + (uint64_t)i);
    time_t end = time(0) + secs;
    uint64_t reqs = 0, quiet = 0;
    int bad = 0;
    while (time(0) < end) {
        /* children that died: started again */
        for (int i = 0; i < NCH; i++) {
            int st;
            if (kids[i] > 0 && waitpid(kids[i], &st, WNOHANG) == kids[i]) {
                start(i, rnd());
                LOG("restart %d", kids[i]);
            }
        }
        switch (rnd() % 256) {
        case 0: {
            int i = (int)(rnd() % NCH);
            kill(kids[i], SIGKILL);     /* (most likely while it waits) */
            LOG("kill %d", kids[i]);
            break;
        }
        case 1:
            LOG("reopen");
            close(dev);                 /* every waiter fails; NT calls fail until it is back */
            if ((dev = open_dev()) < 0)
                return 1;
            break;
        }
        struct pollfd pf = { dev, POLLIN, 0 };
        if (poll(&pf, 1, 200) <= 0) {
            if (++quiet >= 50) {        /* 10 s and no request: the children are stuck */
                printf("rulswfuzz: HANG no request for 10 s (seed %llu, after %llu requests)\n",
                       (unsigned long long)seed, (unsigned long long)reqs);
                for (int i = 0; i < NCH; i++) {
                    char p[64], b[256];
                    snprintf(p, sizeof p, "/proc/%d/stat", kids[i]);
                    int f = open(p, O_RDONLY);
                    long k = f >= 0 ? read(f, b, sizeof b - 1) : 0;
                    b[k > 0 ? k : 0] = 0;
                    if (f >= 0)
                        close(f);
                    printf("rulswfuzz: child %d: %.120s\n", kids[i], b);
                }
                int t = open("/proc/sysrq-trigger", O_WRONLY);
                if (t >= 0) {
                    (void)!write(t, "w", 1);    /* (the kernel's view: what each waits on) */
                    close(t);
                }
                for (int i = 0; i < 64; i++)
                    if (logl[(nlog + i) % 64][0])
                        printf("rulswfuzz: log %s\n", logl[(nlog + i) % 64]);
                printf("rulswfuzz: last answers:");
                for (int i = 0; i < 16; i++)
                    printf(" %d", hist[(nhist + i) % 16]);
                printf("\n");
                bad = 1;
                break;
            }
            continue;
        }
        quiet = 0;
        struct rulsw_req q[16];
        long n = read(dev, q, (rnd() % 16 + 1) * sizeof q[0]);
        for (long i = 0; i + (long)sizeof q[0] <= n; i += sizeof q[0]) {
            reqs++;
            LOG("req tid %d tag %llx kind %u nr %llx", q[i / sizeof q[0]].tid, (unsigned long long)q[i / sizeof q[0]].tag,
                q[i / sizeof q[0]].kind, (unsigned long long)q[i / sizeof q[0]].nr);
            if (q[i / sizeof q[0]].kind != RULSW_GONE)
                answer(&q[i / sizeof q[0]]);
        }
    }
    /* the end: every child (and its threads) killed and reaped */
    for (int i = 0; i < NCH; i++)
        if (kids[i] > 0)
            kill(kids[i], SIGKILL);
    close(dev);
    time_t until = time(0) + 10;
    for (int i = 0; i < NCH; i++) {
        while (kids[i] > 0 && waitpid(kids[i], 0, WNOHANG) == 0 && time(0) < until)
            usleep(10000);
        if (kids[i] > 0 && waitpid(kids[i], 0, WNOHANG) == 0) {
            printf("rulswfuzz: FAIL child %d not reaped 10 s after SIGKILL\n", kids[i]);
            bad = 1;
        }
    }
    if (!bad)
        printf("rulswfuzz: ok (%llu requests)\n", (unsigned long long)reqs);
    return bad;
}
