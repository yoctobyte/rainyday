/* Rainyday: sigaltstack, and the auxiliary vector. Handlers with SA_ONSTACK
   run on the alternate stack (others not); it cannot be changed while on
   it; SS_AUTODISARM; uc_stack; a stack overflow caught there; a new thread
   has none, a forked child keeps it, exec drops it. The auxv: the ids,
   AT_SECURE (for a set-user-id copy of this program, as root), AT_HWCAP,
   AT_PLATFORM, AT_CLKTCK, AT_MINSIGSTKSZ, AT_EXECFN. A frame that cannot be
   written gives SIGSEGV to its handler, the FPU kept. Prints "altstacktest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <asm/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif
#ifndef SS_AUTODISARM
#define SS_AUTODISARM (1U << 31)
#endif

static int bad;

/* from /proc/self/auxv: glibc's getauxval(AT_HWCAP) is its own idea */
static unsigned long aux(unsigned long type)
{
    FILE *f = fopen("/proc/self/auxv", "rb");
    unsigned long kv[2], v = 0;
    while (f && fread(kv, sizeof kv, 1, f) == 1 && kv[0])
        if (kv[0] == type)
            v = kv[1];
    if (f)
        fclose(f);
    return v;
}

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("altstacktest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static char *alt;
static const size_t ALT = 64 * 1024;
static volatile int on_alt, flags_inside, change_err, uc_flags, uc_size_ok;

static int within(void *p)
{
    return (char *)p >= alt && (char *)p < alt + ALT;
}

static void handler(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)si;
    int local;
    on_alt = within(&local);
    stack_t now;
    sigaltstack(0, &now);
    flags_inside = now.ss_flags;
    stack_t other = { .ss_sp = malloc(ALT), .ss_size = ALT };
    change_err = sigaltstack(&other, 0) == 0 ? 0 : errno;
    ucontext_t *uc = ctx;
    uc_flags = uc->uc_stack.ss_flags;
    uc_size_ok = uc->uc_stack.ss_sp == alt && uc->uc_stack.ss_size == ALT;
}

static sigjmp_buf jb;
static volatile int overflow_on_alt;

static void segv(int sig)
{
    (void)sig;
    int local;
    overflow_on_alt = within(&local);
    siglongjmp(jb, 1);
}

#pragma GCC diagnostic ignored "-Winfinite-recursion"
static int deep(int n)
{
    volatile char pad[1024];
    pad[0] = (char)n;
    return deep(n + 1) + pad[0];
}

static void *thread_query(void *arg)
{
    (void)arg;
    stack_t s;
    sigaltstack(0, &s);
    return (void *)(long)s.ss_flags;
}

static void install(int sig, void (*f)(int, siginfo_t *, void *), int flags)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = f;
    sa.sa_flags = SA_SIGINFO | flags;
    sigaction(sig, &sa, 0);
}

#ifdef __x86_64__
static volatile int segvs, hups;
static void count_sig(int s)
{
    if (s == SIGSEGV)
        segvs++;
    else
        hups++;
}

static volatile unsigned long gs_in_handler;
static void gs_handler(int s)
{
    unsigned long g = 0;
    (void)s;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &g);
    gs_in_handler = g;
}
#endif

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "query") == 0) {
        stack_t s;
        sigaltstack(0, &s);
        const char *fn = (const char *)getauxval(AT_EXECFN);       /* the path, not argv[0] */
        return s.ss_flags == SS_DISABLE && fn && strcmp(fn, "/proc/self/exe") == 0 ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "aux") == 0) {
        printf("%lu %lu %lu %lu\n", getauxval(AT_SECURE), getauxval(AT_UID), getauxval(AT_EUID),
               getauxval(AT_GID));
        return 0;
    }

    stack_t s, old;
    check("none at first", sigaltstack(0, &old) == 0 && old.ss_flags == SS_DISABLE);
    alt = malloc(ALT);
    s = (stack_t){ .ss_sp = alt, .ss_size = 1024 };
    check("too small", sigaltstack(&s, 0) == -1 && errno == ENOMEM);
    s = (stack_t){ .ss_sp = alt, .ss_size = ALT, .ss_flags = 77 };
    check("bad flags", sigaltstack(&s, 0) == -1 && errno == EINVAL);
    s = (stack_t){ .ss_sp = alt, .ss_size = ALT };
    check("set", sigaltstack(&s, &old) == 0 && old.ss_flags == SS_DISABLE);
    check("read back", sigaltstack(0, &old) == 0 && old.ss_sp == alt && old.ss_size == ALT &&
                       old.ss_flags == 0);

    /* on it, and not */
    install(SIGUSR1, handler, SA_ONSTACK);
    raise(SIGUSR1);
    check("on the alternate stack", on_alt && flags_inside == SS_ONSTACK && change_err == EPERM);
    check("uc_stack", uc_flags == 0 && uc_size_ok);
    install(SIGUSR2, handler, 0);
    raise(SIGUSR2);
    check("not without SA_ONSTACK", !on_alt && flags_inside == 0 && change_err == 0);
    s = (stack_t){ .ss_sp = alt, .ss_size = ALT };
    sigaltstack(&s, 0);                 /* (the handler changed it) */

    /* SS_AUTODISARM: gone while in the handler, back after */
    s = (stack_t){ .ss_sp = alt, .ss_size = ALT, .ss_flags = SS_AUTODISARM };
    check("autodisarm", sigaltstack(&s, 0) == 0);
    raise(SIGUSR1);
    check("disarmed inside", on_alt && flags_inside == SS_DISABLE && change_err == 0 &&
                             uc_flags == (int)SS_AUTODISARM && uc_size_ok);
    check("rearmed", sigaltstack(0, &old) == 0 && old.ss_sp == alt &&
                     old.ss_flags == (int)SS_AUTODISARM);
    s = (stack_t){ .ss_sp = alt, .ss_size = ALT };
    sigaltstack(&s, 0);

    /* a stack overflow, caught on the alternate stack */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = segv;
    sa.sa_flags = SA_ONSTACK;
    sigaction(SIGSEGV, &sa, 0);
    if (sigsetjmp(jb, 1) == 0)
        deep(0);
    check("overflow caught", overflow_on_alt);

    /* threads, fork, exec */
    pthread_t t;
    void *tf;
    pthread_create(&t, 0, thread_query, 0);
    pthread_join(t, &tf);
    check("thread has none", (long)tf == SS_DISABLE);
    pid_t pid = fork();
    if (pid == 0) {
        sigaltstack(0, &old);
        _exit(old.ss_sp == alt && old.ss_flags == 0 ? 0 : 1);
    }
    int st;
    check("fork keeps it", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    pid = fork();
    if (pid == 0) {
        execl("/proc/self/exe", "altstacktest", "query", (char *)0);
        _exit(127);
    }
    check("exec drops it (and AT_EXECFN)", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* the auxiliary vector */
    check("ids", getauxval(AT_UID) == getuid() && getauxval(AT_EUID) == geteuid() &&
                 getauxval(AT_GID) == getgid() && getauxval(AT_EGID) == getegid());
    check("secure", getauxval(AT_SECURE) == 0);
    check("hwcap", (aux(AT_HWCAP) & 1) != 0);              /* fpu */
    check("auxv file", aux(AT_PAGESZ) == 4096 && aux(AT_UID) == getuid());
    const char *plat = (const char *)getauxval(AT_PLATFORM);
    check("platform", plat && strcmp(plat, sizeof(long) == 8 ? "x86_64" : "i686") == 0);
    check("clktck", getauxval(AT_CLKTCK) == 100);
    check("minsigstksz", getauxval(AT_MINSIGSTKSZ) >= 1024);
    if (getuid() == 0) {
        /* a set-user-id copy, run by someone else: AT_SECURE */
        char path[64];
        /* (the host's /tmp may be nosuid) */
        snprintf(path, sizeof path, "%s/altsuid.%d", access("/var/tmp", W_OK) == 0 ? "/var/tmp" : "/tmp",
                 getpid());
        char buf[65536];
        FILE *in = fopen("/proc/self/exe", "rb"), *out = fopen(path, "wb");
        size_t k;
        while (in && out && (k = fread(buf, 1, sizeof buf, in)) > 0)
            fwrite(buf, 1, k, out);
        if (in)
            fclose(in);
        if (out)
            fclose(out);
        chmod(path, 04755);
        int pfd[2];
        if (pipe(pfd) < 0)
            return 1;
        pid = fork();
        if (pid == 0) {
            dup2(pfd[1], 1);
            if (setgid(1000) || setuid(1000))
                _exit(126);
            execl(path, "altsuid", "aux", (char *)0);
            _exit(127);
        }
        close(pfd[1]);
        char line[64] = "";
        int n = (int)read(pfd[0], line, sizeof line - 1);
        line[n > 0 ? n : 0] = 0;
        waitpid(pid, 0, 0);
        unlink(path);
        check("setuid secure", strcmp(line, "1 1000 0 1000\n") == 0);
        if (strcmp(line, "1 1000 0 1000\n") != 0)
            printf("altstacktest: got \"%s\"\n", line);
    }

#ifdef __x86_64__
    unsigned long gs_now = 0;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &gs_now);
    if (gs_now == 0) {  /* a thread's GS base (NT's TEB under NOT, set by arch_prctl) kept across a handler, as Linux keeps it
                           (not when the C library has it: pxx's thread pointer is GS, its handler entry reads it) */
        static char gsarea[64];
        unsigned long before = (unsigned long)gsarea, in = 0, after = 0;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = gs_handler;
        sigaction(SIGUSR2, &sa, 0);
        syscall(SYS_arch_prctl, ARCH_SET_GS, before);
        raise(SIGUSR2);
        syscall(SYS_arch_prctl, ARCH_GET_GS, &after);
        in = gs_in_handler;
        syscall(SYS_arch_prctl, ARCH_SET_GS, 0UL);
        check("GS base kept across a signal", in == before && after == before);
        if (in != before || after != before)
            printf("altstacktest: GS %#lx: in the handler %#lx, after %#lx\n", before, in, after);
    }
#endif

#ifdef __x86_64__
    {   /* the alternate stack read only: SIGHUP's frame cannot be written,
           so a SIGSEGV goes to the program's handler for it (on the normal
           stack), as Linux's force_sigsegv; the process lives on, and the
           SSE registers are what they were (LTP's signal06) */
        pid_t pid = fork();
        if (pid == 0) {
            char *st = mmap(0, 4 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            stack_t ss = { .ss_sp = st, .ss_size = 4 * 4096, .ss_flags = 0 };
            sigaltstack(&ss, 0);
            struct sigaction sa;
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = count_sig;
            sigaction(SIGSEGV, &sa, 0);
            sa.sa_flags = SA_ONSTACK;
            sigaction(SIGHUP, &sa, 0);
            mprotect(st, 4 * 4096, PROT_READ);
            double in = 123.456, out = 0;
            long tid = syscall(SYS_gettid);
            long r;
            __asm__ volatile ("movsd %[in], %%xmm7\n\t"
                              "syscall\n\t"
                              "movsd %%xmm7, %[out]"
                              : "=a"(r), [out] "=m"(out)
                              : "a"((long)SYS_tkill), "D"(tid), "S"((long)SIGHUP), [in] "m"(in)
                              : "rcx", "r11", "xmm7", "memory");
            _exit(segvs == 1 && hups == 0 && out == in ? 0 : 10 + segvs * 2 + hups);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        check("a frame that cannot be written: SIGSEGV to its handler, the FPU kept",
              WIFEXITED(st) && WEXITSTATUS(st) == 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st))
            printf("altstacktest: unwritable altstack: status %#x\n", st);
    }
#endif

    if (!bad)
        printf("altstacktest: ok\n");
    return bad;
}
