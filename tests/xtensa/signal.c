/* Rainyday on the ESP32-S3 (ticket 0014): signal handlers. SIGUSR1 to
   itself with a restorer of its own (SA_RESTORER), then without one (the
   kernel's trampoline); the handler gets the signal number and a siginfo
   saying who sent it, recurses deep enough to spill the windows of the
   code it interrupted, and the interrupted code finds its registers and
   the stack as they were. The signal is blocked while its handler runs.
   Build: tools/esp32-hello.sh tests/xtensa/signal.c */
#define NR_write        13
#define NR_exit         118
#define NR_getpid       120
#define NR_kill         123
#define NR_rt_sigaction 226
#define NR_rt_sigprocmask 227
#define SIGUSR1         10
#define SA_SIGINFO      4
#define SA_RESTORER     0x04000000

static long sc(long n, long a, long b, long c, long d)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return a2;
}

void *memcpy(void *d, const void *s, unsigned long n)   /* (gcc's struct copies) */
{
    char *a = d;
    const char *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc(NR_write, 1, (long)s, n, 0);
}

static void num(const char *what, long v)
{
    char b[16];
    int i = 15;
    b[i] = 0;
    b[--i] = '\n';
    unsigned long u = v < 0 ? -v : v;
    do
        b[--i] = '0' + u % 10;
    while (u /= 10);
    if (v < 0)
        b[--i] = '-';
    say(what);
    say(b + i);
}

/* the kernel's struct sigaction: handler, flags, restorer, mask */
struct ksa {
    void *handler;
    unsigned long flags;
    void *restorer;
    unsigned mask[2];
};

void my_restorer(void);
__asm__(".text\n.align 4\n.global my_restorer\nmy_restorer:\n"
        "movi a2, 225\nsyscall\n");

static volatile int got, from, mysig, blocked;
static int bad;

static int deep(int n)
{
    volatile int pad[8];
    pad[0] = n;
    return n ? deep(n - 1) + pad[0] : 0;
}

static void handler(int sig, int *info, void *uc)
{
    (void)uc;
    mysig = sig;
    from = info[3];                     /* si_pid: 32-bit siginfo, after three ints */
    unsigned cur[2];
    sc(NR_rt_sigprocmask, 0, 0, (long)cur, 8);
    blocked = (cur[0] >> (SIGUSR1 - 1)) & 1;
    got += deep(20) == 210;
}

static void check(int ok, const char *what)
{
    if (!ok) {
        say("signal: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

/* registers live across the signal: a chain of values the compiler keeps
   in this window */
static int __attribute__((noinline)) around(int seed)
{
    int a = seed * 3, b = seed + 7, c = seed ^ 0x55, d = seed * seed;
    long pid = sc(NR_getpid, 0, 0, 0, 0);
    sc(NR_kill, pid, SIGUSR1, 0, 0);
    return a + b * 2 + c * 3 + d * 5;
}

void _start(void)
{
    long pid = sc(NR_getpid, 0, 0, 0, 0);
    for (int round = 0; round < 2; round++) {
        struct ksa sa = { (void *)handler, SA_SIGINFO, 0, { 0, 0 } };
        if (round == 0) {
            sa.flags |= SA_RESTORER;
            sa.restorer = (void *)my_restorer;
        }
        check(sc(NR_rt_sigaction, SIGUSR1, (long)&sa, 0, 8) == 0, "rt_sigaction");
        struct ksa old;
        sc(NR_rt_sigaction, SIGUSR1, 0, (long)&old, 8);
        check(old.handler == (void *)handler && old.flags == sa.flags, "the old action reads back");
        got = 0;
        int want = 11 * 3 + 18 * 2 + (11 ^ 0x55) * 3 + 121 * 5;
        int r = around(11);
        check(got == 1, "the handler ran (and its deep calls)");
        check(mysig == SIGUSR1, "its signal number");
        check(from == pid, "siginfo's si_pid");
        check(blocked, "the signal blocked in its handler");
        check(r == want, "registers after the handler");
        say(round == 0 ? "signal: with a restorer: done\n" : "signal: without one: done\n");
    }
    say(bad ? "signal: FAILED\n" : "signal: ok\n");
    sc(NR_exit, 0, 0, 0, 0);
}
