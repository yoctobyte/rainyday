/* Rainyday: AVX state. The kernel turns XSAVE on (XCR0 has x87, SSE, AVX)
   and cpuinfo says avx; a YMM register's upper half survives switches
   between threads, a signal handler that uses it, and fork; a signal
   frame holds the XSAVE image (FP_XSTATE_MAGIC1/2, UC_FP_XSTATE) and a
   handler's change to the saved YMM state takes effect; ptrace's
   NT_X86_XSTATE gives the image with XCR0 at byte 464. Skips (ok) on a
   CPU without AVX. Prints "avxtest: ok". */
#define _GNU_SOURCE
#include <cpuid.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("avxtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

typedef struct { uint64_t q[4]; } ymm_t;

static void set_ymm9(const ymm_t *v)
{
    __asm__ volatile("vmovdqu %0, %%ymm9" : : "m"(*v) : "xmm9");
}

static void get_ymm9(ymm_t *v)
{
    __asm__ volatile("vmovdqu %%ymm9, %0" : "=m"(*v));
}

static ymm_t pattern(uint64_t seed)
{
    ymm_t v = { { seed, seed * 3, seed * 5 + 1, seed * 7 + 2 } };
    return v;
}

static int same(ymm_t a, ymm_t b)
{
    return memcmp(&a, &b, sizeof a) == 0;
}

static void *spinner(void *arg)
{
    uint64_t seed = (uint64_t)(uintptr_t)arg;
    ymm_t want = pattern(seed), got;
    set_ymm9(&want);
    for (int i = 0; i < 2000; i++) {
        sched_yield();
        get_ymm9(&got);
        if (!same(got, want))
            return (void *)1;
    }
    return 0;
}

static volatile int magic_ok, xstate_flag;

static void clobber(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)si;
    ymm_t junk = pattern(999);
    set_ymm9(&junk);
    ucontext_t *uc = ctx;
    uint8_t *fp = (uint8_t *)uc->uc_mcontext.fpregs;
    uint32_t m1, xsize, m2;
    memcpy(&m1, fp + 464, 4);
    memcpy(&xsize, fp + 480, 4);
    memcpy(&m2, fp + xsize, 4);
    magic_ok = m1 == 0x46505853 && m2 == 0x46505845;
    xstate_flag = (uc->uc_flags & 1) != 0;
}

static void edit_frame(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)si;
    ucontext_t *uc = ctx;
    uint8_t *fp = (uint8_t *)uc->uc_mcontext.fpregs;
    /* YMM9's upper half: the AVX part (offset from CPUID 0xD.2), 16 bytes each */
    unsigned a, b, c, d;
    __cpuid_count(0xD, 2, a, b, c, d);
    uint64_t hi[2] = { 0x1111111111111111ULL, 0x2222222222222222ULL };
    memcpy(fp + b + 9 * 16, hi, 16);
    fp[512] |= 4;                       /* XSTATE_BV: AVX present */
}

int main(void)
{
    unsigned a, b, c, d;
    __cpuid(1, a, b, c, d);
    if (!(c & (1u << 28)) || !(c & (1u << 26))) {
        printf("avxtest: ok (no AVX here)\n");
        return 0;
    }
    check("osxsave", (c & (1u << 27)) != 0);
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    check("xcr0", (lo & 7) == 7);
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[4096];
    int avx = 0;
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "flags", 5) && strstr(line, " avx"))
            avx = 1;
    if (f)
        fclose(f);
    check("cpuinfo avx", avx);

    /* threads */
    pthread_t t[3];
    for (int i = 0; i < 3; i++)
        pthread_create(&t[i], 0, spinner, (void *)(uintptr_t)(i + 1));
    void *r;
    int fails = 0;
    for (int i = 0; i < 3; i++) {
        pthread_join(t[i], &r);
        fails += r != 0;
    }
    check("threads keep ymm", fails == 0);

    /* a handler that clobbers it; the frame's format */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = clobber;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    ymm_t want = pattern(42), got;
    set_ymm9(&want);
    raise(SIGUSR1);
    get_ymm9(&got);
    check("signal keeps ymm", same(got, want));
    check("frame magic", magic_ok);
    check("uc_fp_xstate", xstate_flag);

    /* a handler that changes the saved state */
    sa.sa_sigaction = edit_frame;
    sigaction(SIGUSR2, &sa, 0);
    set_ymm9(&want);
    raise(SIGUSR2);
    get_ymm9(&got);
    check("frame edit", got.q[0] == want.q[0] && got.q[1] == want.q[1] &&
                        got.q[2] == 0x1111111111111111ULL && got.q[3] == 0x2222222222222222ULL);

    /* fork */
    set_ymm9(&want);
    pid_t pid = fork();
    if (pid == 0) {
        ymm_t g;
        get_ymm9(&g);
        _exit(same(g, want) ? 0 : 1);
    }
    int st;
    check("fork keeps ymm", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* ptrace: the child's YMM9 seen through NT_X86_XSTATE */
    pid = fork();
    if (pid == 0) {
        ymm_t v = pattern(7);
        set_ymm9(&v);
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        raise(SIGSTOP);
        _exit(0);
    }
    waitpid(pid, &st, 0);
    static uint8_t xs[4096];
    struct iovec iov = { xs, sizeof xs };
    long pr = ptrace(PTRACE_GETREGSET, pid, (void *)0x202, &iov);
    __cpuid_count(0xD, 2, a, b, c, d);
    ymm_t seen, v7 = pattern(7);
    memcpy(&seen.q[0], xs + 160 + 9 * 16, 16);
    memcpy(&seen.q[2], xs + b + 9 * 16, 16);
    uint64_t xcr0;
    memcpy(&xcr0, xs + 464, 8);
    check("xstate regset", pr == 0 && iov.iov_len >= 576 && (xcr0 & 7) == 7 && same(seen, v7));
    ptrace(PTRACE_CONT, pid, 0, 0);
    waitpid(pid, &st, 0);

    if (!bad)
        printf("avxtest: ok\n");
    return bad;
}
