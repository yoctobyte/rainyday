/* ntsynctest (ticket 0085): Linux's own ntsync selftest (user/ntsync-selftest, unmodified) run
   against /dev/ntsync (a kernel built with CONFIG_NTSYNC=y): "ntsynctest: ok" when all its tests pass.
     tools/units.sh KERNEL ntsynctest */
#define _GNU_SOURCE                     /* (as the selftests' Makefile builds them) */
#undef _FORTIFY_SOURCE                  /* (glibc's checked open() wants optimisation: off at -O0 below) */
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#pragma GCC optimize("O0")              /* (as the selftests' Makefile builds them: at -O2 stress_wait's counter, a
                                           static whose address never escapes, stays in a register across the ioctls) */
#define main ntsync_selftest_main
#include "ntsync-selftest/ntsync.c"
#undef main
#pragma GCC reset_options

int main(int argc, char **argv)
{
    if (access("/dev/ntsync", F_OK)) {
        printf("ntsynctest: no /dev/ntsync (a kernel without CONFIG_NTSYNC)\n");
        return 1;
    }
    /* time namespaces: Rainyday has none yet (unshare(CLONE_NEWTIME) fails, not with EPERM), so the
       test of a wait's deadline in one is left out, and said so; it runs once they exist */
    char *args[] = { argv[0], "-T", "wait_any_monotonic_timens", 0 };
    int no_timens = 0;
    pid_t t = fork();
    if (t == 0)
        _exit(unshare(CLONE_NEWTIME) == 0 || errno == EPERM ? 0 : 1);
    int ts = 0;
    waitpid(t, &ts, 0);
    if (WIFEXITED(ts) && WEXITSTATUS(ts) == 1) {
        no_timens = 1;
        printf("ntsynctest: no time namespaces: wait_any_monotonic_timens left out\n");
    }
    /* its timens test moves CLOCK_MONOTONIC 10 s back, which Linux (and Rainyday) refuse (ERANGE) while
       the clock is under 10 s: a test VM is often that young */
    struct timespec up;
    clock_gettime(CLOCK_MONOTONIC, &up);
    if (!no_timens && up.tv_sec < 12)
        sleep((unsigned)(12 - up.tv_sec));
    (void)argc;
    fflush(stdout);
    pid_t p = fork();
    if (p == 0)
        _exit(no_timens ? ntsync_selftest_main(3, args) : ntsync_selftest_main(1, argv));
    int st = 0;
    waitpid(p, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        printf("ntsynctest: ok\n");
    else
        printf("ntsynctest: FAIL (status %#x)\n", st);
    return 0;
}
