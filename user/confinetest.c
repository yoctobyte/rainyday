/* confinetest: the userland drivers' system call filter (drivers/lib/confine.c)
   on this CPU: a listed call works, others get EPERM, and tgkill reaches its
   own threads only. (drivers/lib/confine_test.c is the whole confinement,
   around a real device.) Prints "confinetest: ok". */
#include "../drivers/lib/confine.c"
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>

static volatile sig_atomic_t got;
static void on_usr1(int s) { (void)s; got = 1; }

static const int allowed[] = {
    SYS_read, SYS_write, SYS_writev, SYS_exit, SYS_exit_group, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn,
#ifdef SYS_sigreturn
    SYS_sigreturn,
#endif
};

static int refused(long r) { return r == -1 && errno == EPERM; }

/* 0, or the number of the check that failed */
static int confined(pid_t parent)
{
    signal(SIGUSR1, on_usr1);
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
        return 1;
    if (confine_syscalls(allowed, (int)(sizeof allowed / sizeof allowed[0])) < 0)
        return 2;
    pid_t me = (pid_t)syscall(SYS_getpid);
    if (me <= 0)
        return 3;
    if (!refused(syscall(SYS_getppid)))
        return 4;
    if (!refused(syscall(SYS_openat, AT_FDCWD, "/", O_RDONLY)))
        return 5;
    if (!refused(syscall(SYS_kill, parent, 0)))
        return 6;
    if (!refused(syscall(SYS_tgkill, parent, parent, 0)))
        return 7;
    if (syscall(SYS_tgkill, me, (pid_t)syscall(SYS_gettid), SIGUSR1) != 0 || !got)
        return 8;
    return 0;
}

int main(void)
{
    pid_t parent = getpid(), pid = fork();
    if (pid == 0)
        _exit(confined(parent));
    int st = -1;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || st != 0) {
        printf("confinetest: FAIL check %d (status %#x)\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1, (unsigned)st);
        return 1;
    }
    printf("confinetest: ok\n");
    return 0;
}
