/* Rainyday: seccomp. Strict mode; filters answering errno, SIGSYS (with its
   siginfo), kill-process and kill-thread; stacked filters (the strictest
   answer, the newest of equals); the arguments; inheritance across fork
   and exec; who may install one; bad programs; the tracer's answer;
   TSYNC; the status lines. Prints "seccomptest: ok". Run as root. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined __aarch64__ || defined __riscv || defined __loongarch__
#if defined __riscv && __riscv_xlen == 32
#define ARCH_HERE AUDIT_ARCH_RISCV32
#elif defined __riscv
#define ARCH_HERE AUDIT_ARCH_RISCV64
#elif defined __loongarch__
#define ARCH_HERE AUDIT_ARCH_LOONGARCH64
#else
#define ARCH_HERE AUDIT_ARCH_AARCH64
#endif
#define SYS_getpgrp SYS_getsid           /* (there is none: another harmless call) */
#define TRAP_RET 0                       /* the skipped call returns its first argument (0 here) */
#elif defined __powerpc64__
#define ARCH_HERE AUDIT_ARCH_PPC64LE
#define TRAP_RET 0
#elif defined __s390x__
#define ARCH_HERE AUDIT_ARCH_S390X
#define TRAP_RET 0
#elif defined __arm__
#define ARCH_HERE AUDIT_ARCH_ARM
#define TRAP_RET 0
#elif defined __mips__
#define ARCH_HERE AUDIT_ARCH_MIPS
#define TRAP_RET SYS_getppid
#elif defined __i386__
#define ARCH_HERE AUDIT_ARCH_I386
#define TRAP_RET SYS_getppid
#else
#define ARCH_HERE AUDIT_ARCH_X86_64
#define TRAP_RET SYS_getppid
#endif
#ifndef SYS_SECCOMP                     /* (older C libraries lack it: si_code of a seccomp SIGSYS) */
#define SYS_SECCOMP 1
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("seccomptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

#define NR offsetof(struct seccomp_data, nr)
#define ARCH offsetof(struct seccomp_data, arch)
#define ARG0 (offsetof(struct seccomp_data, args[0]) + (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? 4 : 0))    /* (its low word) */

/* a filter: if the call is nr, answer ret; otherwise allow */
static int install(int nr, unsigned ret, unsigned flags)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ARCH),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH_HERE, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, NR),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, ret),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog p = { sizeof f / sizeof f[0], f };
    return (int)syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, flags, &p);
}

static int status_of(pid_t pid)
{
    int st;
    return waitpid(pid, &st, 0) == pid ? st : -1;
}

static volatile siginfo_t got;

static void on_sys(int sig, siginfo_t *si, void *uc)
{
    (void)sig, (void)uc;
    got = *si;
}

static void *thread_dies(void *arg)
{
    (void)arg;
    syscall(SYS_getpgrp);               /* killed here */
    return (void *)1;
}

static volatile int thread_ready, thread_go;
static volatile long thread_r;

static void *thread_waits(void *arg)
{
    (void)arg;
    thread_ready = 1;
    while (!thread_go)
        usleep(1000);
    thread_r = syscall(SYS_getppid) == -1 ? -errno : 0;
    return 0;
}

static long status_val(const char *key)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    long v = -1;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, n) == 0)
            v = strtol(line + n, 0, 10);
    if (f)
        fclose(f);
    return v;
}

/* the register a tracer finds a call's number in, and changes it (a word of
   NT_PRSTATUS's set; none: a request of its own) */
#if defined __riscv
#define NR_WORD 17
#elif defined __loongarch__
#define NR_WORD 11
#elif defined __powerpc64__
#define NR_WORD 0
#elif defined __s390x__
#define NR_WORD 4
#elif defined __mips__
#define NR_WORD 8
#elif defined __i386__
#define NR_WORD 11
#elif defined __x86_64__
#define NR_WORD 15
#endif

/* the number at a stop, and another put there (to: 0, none) */
static long stop_nr(pid_t pid, long to)
{
#if defined __aarch64__
    int nr = 0;
    struct iovec io = { &nr, sizeof nr };
    ptrace(PTRACE_GETREGSET, pid, (void *)0x404, &io);      /* NT_ARM_SYSTEM_CALL */
    long was = nr;
    nr = (int)to;
    if (to)
        ptrace(PTRACE_SETREGSET, pid, (void *)0x404, &io);
    return was;
#elif defined __arm__
    long r[18];
    struct iovec io = { r, sizeof r };
    ptrace(PTRACE_GETREGSET, pid, (void *)1, &io);
    if (to)
        ptrace(23, pid, 0, (void *)to);                     /* PTRACE_SET_SYSCALL */
    return r[7];
#else
    long r[64];
    struct iovec io = { r, sizeof r };
    ptrace(PTRACE_GETREGSET, pid, (void *)1, &io);
    long was = r[NR_WORD];
    r[NR_WORD] = to;
    if (to)
        ptrace(PTRACE_SETREGSET, pid, (void *)1, &io);
    return was;
#endif
}

/* at seccomp's stop a tracer sees the call's number and may change it: to
   another call's, or to -1 for none (what the program then gets: ENOSYS, or
   on ARM its first argument, still in the result's register) */
static void trace_changes(void)
{
#if defined __aarch64__ || defined __arm__
#define SKIPPED(r) ((r) == 1234)
#elif defined __powerpc64__             /* (Linux 7.3 says 0 there, whatever the tracer sets) */
#define SKIPPED(r) (((r) == -1 && errno == ENOSYS) || (r) == 0)
#else
#define SKIPPED(r) ((r) == -1 && errno == ENOSYS)
#endif
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getppid, SECCOMP_RET_TRACE | 6, 0);
        raise(SIGSTOP);
        long a = syscall(SYS_getppid, 1234L);
        errno = 0;
        long b = syscall(SYS_getppid, 1234L);
        int no = !SKIPPED(b);
        if (no)
            printf("seccomptest: the call taken away gave %ld (errno %d)\n", b, errno), fflush(stdout);
        _exit((a != getpid()) | no << 1 | (syscall(SYS_getppid, 1234L) != getppid()) << 2);      /* (four of them) */
    }
    int st, events = 0;
    long seen[3] = { 0, 0, 0 };
    check("changes: stopped", waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st));
    check("changes: seize", ptrace(PTRACE_SEIZE, pid, 0, (void *)PTRACE_O_TRACESECCOMP) == 0);
    kill(pid, SIGCONT);
    while (waitpid(pid, &st, __WALL) == pid && WIFSTOPPED(st)) {
        int sig = WSTOPSIG(st);
        if ((st >> 8) == (SIGTRAP | (PTRACE_EVENT_SECCOMP << 8))) {
            if (events < 3)
                seen[events] = stop_nr(pid, events == 0 ? SYS_getpid : events == 1 ? -1 : 0);
            events++;
            sig = 0;
        }
        ptrace(PTRACE_CONT, pid, 0, (void *)(long)(sig == SIGCONT || (st >> 16) ? 0 : sig));
    }
    check("changes: the number", events == 4 && seen[0] == SYS_getppid && seen[1] == SYS_getppid && seen[2] == SYS_getppid);
    check("changes: another call", WIFEXITED(st) && !(WEXITSTATUS(st) & 1));
    check("changes: no call", WIFEXITED(st) && !(WEXITSTATUS(st) & 2));
    check("changes: left alone", WIFEXITED(st) && !(WEXITSTATUS(st) & 4));
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "inherited") == 0) {
        long r = syscall(SYS_getppid);
        return r == -1 && errno == 77 ? 0 : 1;
    }
    pid_t pid;
    int st;

    /* the probe Firefox makes (SandboxInfo), unprivileged and without
       no_new_privs: a null program is EFAULT where seccomp is there; a
       real one is EACCES (Linux's order: the program, then the right) */
    pid = fork();
    if (pid == 0) {
        if (setgid(65534) || setuid(65534))
            _exit(2);
        struct sock_filter allow = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
        struct sock_fprog one = { 1, &allow };
        int ok = prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, 0) == -1 && errno == EFAULT;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, 0) == -1 && errno == EFAULT;
        ok &= prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &one) == -1 && errno == EACCES;
        _exit(ok ? 0 : 1);
    }
    st = status_of(pid);
    check("probe: EFAULT for a null program, EACCES without no_new_privs", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* strict: write passes, anything else kills */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_STRICT);
        syscall(SYS_write, 1, "", 0);
        syscall(SYS_getpid);
        syscall(SYS_exit, 3);
    }
    st = status_of(pid);
    check("strict", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);

    /* errno; the status lines; inheritance through exec */
    pid = fork();
    if (pid == 0) {
        int ok = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
                 install(SYS_getppid, SECCOMP_RET_ERRNO | 77, 0) == 0;
        ok &= syscall(SYS_getppid) == -1 && errno == 77;
        ok &= syscall(SYS_getpid) == getpid();
        ok &= prctl(PR_GET_SECCOMP) == 2 && status_val("Seccomp:") == 2 &&
              status_val("Seccomp_filters:") == 1;
        if (!ok)
            _exit(1);
        execl("/proc/self/exe", "seccomptest", "inherited", (char *)0);
        _exit(2);
    }
    st = status_of(pid);
    check("errno, exec", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* SIGSYS */
    pid = fork();
    if (pid == 0) {
        struct sigaction sa = { 0 };
        sa.sa_sigaction = on_sys;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSYS, &sa, 0);
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getppid, SECCOMP_RET_TRAP | 9, 0);
        long r = syscall(SYS_getppid, 0);       /* skipped: rax still holds the number, as on Linux */
        int ok = r == TRAP_RET && got.si_signo == SIGSYS && got.si_code == SYS_SECCOMP &&
                 got.si_syscall == SYS_getppid && got.si_arch == ARCH_HERE &&
                 got.si_errno == 9 && got.si_call_addr != 0;
        if (!ok)
            printf("seccomptest: trap r %ld errno %d signo %d code %d syscall %d arch %#x si_errno %d addr %p\n",
                   r, errno, got.si_signo, got.si_code, got.si_syscall, got.si_arch, got.si_errno,
                   got.si_call_addr), fflush(stdout);
        _exit(!ok);
    }
    st = status_of(pid);
    check("trap", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* kill the process */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getppid, SECCOMP_RET_KILL_PROCESS, 0);
        syscall(SYS_getppid);
        _exit(0);
    }
    st = status_of(pid);
    check("kill process", WIFSIGNALED(st) && WTERMSIG(st) == SIGSYS);

    /* kill a thread: the rest go on */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getpgrp, SECCOMP_RET_KILL_THREAD, 0);
        pthread_t th;
        void *res = 0;
        pthread_create(&th, 0, thread_dies, 0);
        pthread_join(th, &res);
        _exit(res == 0 ? 0 : 1);
    }
    st = status_of(pid);
    check("kill thread", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* stacked: the strictest wins, and of equals the newest */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0);
        install(SYS_getppid, SECCOMP_RET_ERRNO | 2, 0);
        int ok = syscall(SYS_getppid) == -1 && errno == 2;
        install(SYS_getppid, SECCOMP_RET_LOG, 0);
        ok &= syscall(SYS_getppid) == -1 && errno == 2;
        ok &= status_val("Seccomp_filters:") == 3;
        install(SYS_getppid, SECCOMP_RET_KILL_PROCESS, 0);
        if (!ok)
            _exit(1);
        syscall(SYS_getppid);
        _exit(0);
    }
    st = status_of(pid);
    check("stacked", WIFSIGNALED(st) && WTERMSIG(st) == SIGSYS);

    /* an argument: write to fd 99 refused, other writes pass */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        struct sock_filter f[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, NR),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_write, 0, 3),
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ARG0),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 99, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EBADFD),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        struct sock_fprog p = { 6, f };
        int ok = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p) == 0;
        dup2(1, 99);
        ok &= write(99, "", 0) == -1 && errno == EBADFD;
        ok &= write(1, "", 0) == 0;
        _exit(!ok);
    }
    st = status_of(pid);
    check("argument", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* who may: without no_new_privs, only with CAP_SYS_ADMIN */
    pid = fork();
    if (pid == 0) {
        int ok = setresuid(1000, 1000, 1000) == 0;
        ok &= install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0) == -1 && errno == EACCES;
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        ok &= install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0) == 0;
        _exit(!ok);
    }
    st = status_of(pid);
    check("who may", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* bad programs, and the queries */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        struct sock_filter byte[] = { BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 0),
                                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
        struct sock_filter past[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 64),
                                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
        struct sock_filter odd[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 2),
                                     BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
        struct sock_filter noret[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 0) };
        struct sock_fprog p1 = { 2, byte }, p2 = { 2, past }, p3 = { 2, odd }, p4 = { 1, noret },
                          p5 = { 0, byte };
        int ok = 1;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p1) == -1 && errno == EINVAL;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p2) == -1 && errno == EINVAL;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p3) == -1 && errno == EINVAL;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p4) == -1 && errno == EINVAL;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p5) == -1 && errno == EINVAL;
        ok &= syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0x1000, &p1) == -1 && errno == EINVAL;
        unsigned a = SECCOMP_RET_ALLOW;
        ok &= syscall(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, &a) == 0;
        a = SECCOMP_RET_KILL_PROCESS;
        ok &= syscall(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, &a) == 0;
        a = 0x12340000;
        ok &= syscall(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, &a) == -1 && errno == EOPNOTSUPP;
        ok &= prctl(PR_GET_SECCOMP) == 0;
        _exit(!ok);
    }
    st = status_of(pid);
    check("bad programs", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* TRACE: no tracer, ENOSYS; a tracer hears of it and lets it run */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        install(SYS_getppid, SECCOMP_RET_TRACE | 5, 0);
        int ok = syscall(SYS_getppid) == -1 && errno == ENOSYS;
        if (!ok)
            _exit(1);
        raise(SIGSTOP);                 /* the tracer seizes us now */
        _exit(syscall(SYS_getppid) == getppid() ? 0 : 2);
    }
    check("trace: stopped", waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st));
    check("seize", ptrace(PTRACE_SEIZE, pid, 0, (void *)PTRACE_O_TRACESECCOMP) == 0);
    kill(pid, SIGCONT);
    int events = 0;
    for (;;) {
        if (waitpid(pid, &st, __WALL) != pid)
            break;
        if (WIFEXITED(st) || WIFSIGNALED(st))
            break;
        if ((st >> 8) == (SIGTRAP | (PTRACE_EVENT_SECCOMP << 8))) {
            unsigned long msg = 0;
            ptrace(PTRACE_GETEVENTMSG, pid, 0, &msg);
            events += msg == 5;
            ptrace(PTRACE_CONT, pid, 0, 0);
        } else {
            int sig = WSTOPSIG(st);
            ptrace(PTRACE_CONT, pid, 0, (void *)(long)(sig == SIGCONT || (st >> 16) ? 0 : sig));
        }
    }
    check("trace", WIFEXITED(st) && WEXITSTATUS(st) == 0 && events >= 1);

    trace_changes();

    /* TSYNC: the other threads get it too */
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        pthread_t th;
        pthread_create(&th, 0, thread_waits, 0);
        while (!thread_ready)
            usleep(1000);
        long r = install(SYS_getppid, SECCOMP_RET_ERRNO | 33, SECCOMP_FILTER_FLAG_TSYNC);
        thread_go = 1;
        pthread_join(th, 0);
        _exit(r == 0 && thread_r == -33 ? 0 : 1);
    }
    st = status_of(pid);
    check("tsync", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    if (!bad)
        printf("seccomptest: ok\n");
    return bad;
}
