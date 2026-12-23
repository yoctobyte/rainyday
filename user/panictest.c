/* Rainyday: no kernel panic from user mode (ticket 0021).
   Each case runs in a child (as uid 1000 when started as root), and must
   end in an error or a signal for that child, never in the kernel:
     nt       RFLAGS.NT set, then a system call (the audit's H1: the iretq
              back faulted in the kernel and panicked)
     sigret   a signal handler returns to a non-canonical rip
     entry    exec of an ELF whose entry point is non-canonical
     setfs    arch_prctl(ARCH_SET_FS) with a non-canonical base: EPERM
     settls   clone(CLONE_SETTLS) with one: EPERM
   Prints "panictest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#ifdef __i386__
#define REG_RIP REG_EIP
#endif

#define BAD 0x8000000000000000ULL       /* non-canonical */

static int fail(const char *what, int err)
{
    printf("panictest: FAIL %s (errno %d)\n", what, err);
    return 1;
}

static void become_user(void)
{
    if (getuid() == 0 && (setgid(1000) || setuid(1000)))
        _exit(90);
}

/* the case's child: 0 for "an error came back", or dies by a signal */
static int run(const char *name, int (*fn)(void))
{
    fflush(stdout);
    pid_t c = fork();
    if (c < 0)
        return fail("fork", errno);
    if (c == 0) {
        become_user();
        _exit(fn());
    }
    int st;
    if (waitpid(c, &st, 0) != c)
        return fail("waitpid", errno);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        return 0;
    if (WIFSIGNALED(st))
        return 0;
    printf("panictest: FAIL %s: child exit %d\n", name, WEXITSTATUS(st));
    return 1;
}

static int nt(void)
{
    long r;
    __asm__ volatile("pushf; orq $0x4000, (%%rsp); popf;"
                     "mov $39, %%eax; syscall;"              /* getpid */
                     "pushf; andq $~0x4000, (%%rsp); popf"
                     : "=a"(r) : : "rcx", "r11", "memory");
    return r == getpid() ? 0 : 1;
}

static void to_bad(int sig, siginfo_t *si, void *ctx)
{
    (void)sig; (void)si;
    ((ucontext_t *)ctx)->uc_mcontext.gregs[REG_RIP] = (greg_t)BAD;
}

static int sigret(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = to_bad;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    raise(SIGUSR1);
    return 3;                           /* (the return went somewhere else) */
}

static char entry_path[] = "/tmp/panictest-entry";

/* (in the parent, before the uid drop) a copy of this program with its
   entry point made non-canonical */
static int make_entry(void)
{
    int in = open("/proc/self/exe", O_RDONLY), out = open(entry_path, O_CREAT | O_TRUNC | O_WRONLY, 0755);
    if (in < 0 || out < 0)
        return -1;
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n)
            return -1;
    uint64_t e = BAD;
    if (pwrite(out, &e, 8, 24) != 8)    /* e_entry */
        return -1;
    close(in);
    return close(out);
}

static int entry(void)
{
    char *argv[] = { entry_path, "x", 0 };
    execv(entry_path, argv);
    return 0;                           /* (refused: ENOEXEC; Linux runs it and it dies of SIGSEGV) */
}

static int setfs(void)
{
    return syscall(SYS_arch_prctl, 0x1002, BAD) < 0 && errno == EPERM ? 0 : 5;
}

static int settls(void)
{
    long r = syscall(SYS_clone, CLONE_SETTLS | SIGCHLD, 0, 0, 0, BAD);
    if (r == 0)
        _exit(0);                       /* (the child: should not be) */
    if (r > 0) {
        waitpid((pid_t)r, 0, 0);
        return 6;
    }
    return errno == EPERM ? 0 : 6;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1)                       /* (the bad-entry copy, if it ever ran) */
        return 0;
    int bad = 0;
    bad |= run("nt", nt);
    bad |= run("sigret", sigret);
    if (make_entry() < 0)
        return fail("copy /proc/self/exe", errno);
    bad |= run("entry", entry);
    unlink(entry_path);
    bad |= run("setfs", setfs);
    bad |= run("settls", settls);
    if (bad)
        return 1;
    printf("panictest: ok\n");
    return 0;
}
