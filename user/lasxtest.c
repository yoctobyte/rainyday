/* lasxtest: loongarch64's floating-point and vector registers (LASX: 256
   bits, whose low 64 are f0..f31) are a program's own: kept while others
   run, copied by fork, put back after a signal's handler, seen by a tracer;
   the condition flags and the rounding mode too. As vectortest.c. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LASX __attribute__((noinline, target("lasx")))
#define NREG 24                         /* (xr24..31 hold what a caller keeps: left alone) */

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("lasxtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* every word of xr0..xr23 = c; a flag and the rounding mode by c */
static LASX void fill(int c)
{
    __asm__ volatile ("xvreplgr2vr.w $xr0, %0\n"
                      "xvreplgr2vr.w $xr1, %0\n"
                      "xvreplgr2vr.w $xr2, %0\n"
                      "xvreplgr2vr.w $xr3, %0\n"
                      "xvreplgr2vr.w $xr4, %0\n"
                      "xvreplgr2vr.w $xr5, %0\n"
                      "xvreplgr2vr.w $xr6, %0\n"
                      "xvreplgr2vr.w $xr7, %0\n"
                      "xvreplgr2vr.w $xr8, %0\n"
                      "xvreplgr2vr.w $xr9, %0\n"
                      "xvreplgr2vr.w $xr10, %0\n"
                      "xvreplgr2vr.w $xr11, %0\n"
                      "xvreplgr2vr.w $xr12, %0\n"
                      "xvreplgr2vr.w $xr13, %0\n"
                      "xvreplgr2vr.w $xr14, %0\n"
                      "xvreplgr2vr.w $xr15, %0\n"
                      "xvreplgr2vr.w $xr16, %0\n"
                      "xvreplgr2vr.w $xr17, %0\n"
                      "xvreplgr2vr.w $xr18, %0\n"
                      "xvreplgr2vr.w $xr19, %0\n"
                      "xvreplgr2vr.w $xr20, %0\n"
                      "xvreplgr2vr.w $xr21, %0\n"
                      "xvreplgr2vr.w $xr22, %0\n"
                      "xvreplgr2vr.w $xr23, %0"
                      : : "r"(c * 0x01010101) : "memory");
    __asm__ volatile ("movgr2cf $fcc3, %0\nmovgr2fcsr $fcsr0, %1" : : "r"(c & 1), "r"((c & 3) << 8) : "memory");
}

static LASX int filled(int c)
{
    static int b[NREG][8] __attribute__((aligned(32)));
    int flag, mode;
    __asm__ volatile ("xvst $xr0, %0, 0\n"
                      "xvst $xr1, %0, 32\n"
                      "xvst $xr2, %0, 64\n"
                      "xvst $xr3, %0, 96\n"
                      "xvst $xr4, %0, 128\n"
                      "xvst $xr5, %0, 160\n"
                      "xvst $xr6, %0, 192\n"
                      "xvst $xr7, %0, 224\n"
                      "xvst $xr8, %0, 256\n"
                      "xvst $xr9, %0, 288\n"
                      "xvst $xr10, %0, 320\n"
                      "xvst $xr11, %0, 352\n"
                      "xvst $xr12, %0, 384\n"
                      "xvst $xr13, %0, 416\n"
                      "xvst $xr14, %0, 448\n"
                      "xvst $xr15, %0, 480\n"
                      "xvst $xr16, %0, 512\n"
                      "xvst $xr17, %0, 544\n"
                      "xvst $xr18, %0, 576\n"
                      "xvst $xr19, %0, 608\n"
                      "xvst $xr20, %0, 640\n"
                      "xvst $xr21, %0, 672\n"
                      "xvst $xr22, %0, 704\n"
                      "xvst $xr23, %0, 736"
                      : : "r"(b) : "memory");
    __asm__ volatile ("movcf2gr %0, $fcc3\nmovfcsr2gr %1, $fcsr0" : "=r"(flag), "=r"(mode));
    if (flag != (c & 1) || (mode >> 8 & 3) != (c & 3))
        return 0;
    for (int r = 0; r < NREG; r++)
        for (int i = 0; i < 8; i++)
            if (b[r][i] != c * 0x01010101)
                return 0;
    return 1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static volatile int alarms;
static void on_alarm(int sig)
{
    (void)sig;
    fill(0xEE);
    alarms++;
}

int main(void)
{
    if (!(getauxval(AT_HWCAP) & 1 << 5)) {
        printf("lasxtest: ok (no LASX)\n");
        return 0;
    }

    /* six that count on them, on fewer CPUs */
    pid_t kid[6];
    for (int k = 0; k < 6; k++)
        if ((kid[k] = fork()) == 0) {
            double end = now() + 1;
            while (now() < end)
                for (int i = 0; i < 20; i++) {
                    fill(k * 16 + i);
                    for (volatile int w = 0; w < 20000; w++)
                        ;
                    if (!filled(k * 16 + i))
                        _exit(1);
                }
            _exit(0);
        }
    int st, wrong = 0;
    for (int k = 0; k < 6; k++)
        wrong += waitpid(kid[k], &st, 0) != kid[k] || st != 0;
    check("kept while others run", !wrong);

    fill(0x40);
    pid_t c = syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);  /* (a libc built for vectors uses them in its fork) */
    if (c == 0)
        syscall(SYS_exit, filled(0x40) ? 0 : 1);
    int mine = filled(0x40);
    check("kept over a fork", mine);
    check("fork copies them", waitpid(c, &st, 0) == c && st == 0);

    signal(SIGALRM, on_alarm);
    struct itimerval it = { { 0, 10000 }, { 0, 10000 } };
    setitimer(ITIMER_REAL, &it, 0);
    wrong = 0;
    for (int i = 0; alarms < 20; i++) {
        fill(i & 127);
        for (volatile int w = 0; w < 50000; w++)
            ;
        wrong += !filled(i & 127);
    }
    it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_REAL, &it, 0);
    check("a handler's use of them", !wrong);

    /* a tracer: NT_LOONGARCH_LASX, the 32 registers; NT_PRFPREG, their low halves, the flags, fcsr */
    if ((c = fork()) == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        fill(0x21);
        syscall(SYS_kill, syscall(SYS_getpid), SIGSTOP);
        syscall(SYS_exit, filled(0x51) ? 0 : 1);
    }
    static int r[32][8];
    static struct { unsigned long f[32], fcc; unsigned fcsr, pad; } fp;
    struct iovec io = { r, sizeof r }, fio = { &fp, sizeof fp };
    check("traced", waitpid(c, &st, 0) == c && WIFSTOPPED(st));
    check("getregset", ptrace(PTRACE_GETREGSET, c, (void *)0xa03, &io) == 0 && io.iov_len == sizeof r);
    check("its registers", r[0][0] == 0x21212121 && r[NREG - 1][7] == 0x21212121);
    check("fp regset", ptrace(PTRACE_GETREGSET, c, (void *)2, &fio) == 0 && fp.f[5] == 0x2121212121212121UL &&
                       (fp.fcc >> 24 & 0xFF) == 1 && (fp.fcsr >> 8 & 3) == 1);
    for (int i = 0; i < NREG; i++)
        for (int k = 0; k < 8; k++)
            r[i][k] += 0x30303030;
    check("setregset", ptrace(PTRACE_SETREGSET, c, (void *)0xa03, &io) == 0);
    ptrace(PTRACE_CONT, c, 0, 0);
    check("as the tracer set them", waitpid(c, &st, 0) == c && st == 0);
    printf("lasxtest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}
