/* vectortest: riscv64's vector registers are a program's own: kept while
   others run, copied by fork, put back after a signal's handler, seen by a
   tracer; and off (no hwcap) or on, never half. */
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

#define V(...) ".option push\n.option arch, +v\n" __VA_ARGS__ "\n.option pop\n"
#define VREGS "memory"

static int bad;
static unsigned long vlenb;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("vectortest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* every byte of v0..v31 = c, c+1, c+2, c+3 by groups of eight; vl and vtype stay so */
static void fill(int c)
{
    unsigned long vl;
    __asm__ volatile (V("vsetvli %0, zero, e8, m8, ta, ma\nvmv.v.x v0, %1\nvmv.v.x v8, %2\nvmv.v.x v16, %3\nvmv.v.x v24, %4")
                      : "=&r"(vl) : "r"(c), "r"(c + 1), "r"(c + 2), "r"(c + 3) : VREGS);
}

static int filled(int c)
{
    static unsigned char b[4][8 * 1024];
    unsigned long vl, vt;
    __asm__ volatile (V("csrr %0, vl\ncsrr %1, vtype") : "=r"(vl), "=r"(vt));
    __asm__ volatile (V("vs8r.v v0, (%0)\nvs8r.v v8, (%1)\nvs8r.v v16, (%2)\nvs8r.v v24, (%3)")
                      : : "r"(b[0]), "r"(b[1]), "r"(b[2]), "r"(b[3]) : VREGS);
    if (vl != 8 * vlenb || vt != 0xC3)
        return 0;
    for (int g = 0; g < 4; g++)
        for (unsigned long i = 0; i < 8 * vlenb; i++)
            if (b[g][i] != (unsigned char)(c + g))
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
    if (!(getauxval(AT_HWCAP) & 1UL << ('v' - 'a'))) {
        /* not offered: then a vector instruction is SIGILL */
        pid_t c = fork();
        if (c == 0) {
            fill(1);
            _exit(0);
        }
        int st;
        waitpid(c, &st, 0);
        check("none: SIGILL", WIFSIGNALED(st) && WTERMSIG(st) == SIGILL);
        printf("vectortest: %s\n", bad ? "FAIL" : "ok");
        return bad;
    }
    __asm__ volatile (V("csrr %0, vlenb") : "=r"(vlenb));       /* (a first use too) */
    check("vlenb", vlenb >= 16 && vlenb <= 1024);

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

    /* a tracer: NT_RISCV_VECTOR, vstart, vl, vtype, vcsr, vlenb, v0..v31 */
    if ((c = fork()) == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        fill(0x21);
        raise(SIGSTOP);
        _exit(filled(0x51) ? 0 : 1);
    }
    static unsigned long r[5 + 32 * 1024 / 8];
    struct iovec io = { r, sizeof r };
    check("traced", waitpid(c, &st, 0) == c && WIFSTOPPED(st));
    check("getregset", ptrace(PTRACE_GETREGSET, c, (void *)0x900, &io) == 0 && io.iov_len == 40 + 32 * vlenb);
    unsigned char *v = (unsigned char *)(r + 5);
    check("its registers", r[1] == 8 * vlenb && r[4] == vlenb && v[0] == 0x21 && v[32 * vlenb - 1] == 0x24);
    for (unsigned long i = 0; i < 32 * vlenb; i++)
        v[i] += 0x30;
    check("setregset", ptrace(PTRACE_SETREGSET, c, (void *)0x900, &io) == 0);
    ptrace(PTRACE_CONT, c, 0, 0);
    check("as the tracer set them", waitpid(c, &st, 0) == c && st == 0);
    printf("vectortest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}
