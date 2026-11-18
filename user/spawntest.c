/* Rainyday: GLib's two ways of starting a program (gspawn-posix.c 2.88):
   posix_spawn with stdin dup2'd from /dev/null, and fork + exec, each with
   fd 0 open and closed in the parent. The child must have /dev/null as fd
   0; the parent closes its /dev/null as GLib does. (Looking for who closed
   the XFCE programs' fd 0: it was SO_PEERPIDFD, see peerfdtest.c.)
   Prints "spawntest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static char *self;
static int bad;

static void report(const char *how)
{
    struct stat st;
    int ok = fstat(0, &st) == 0;
    ok = ok && S_ISCHR(st.st_mode);
    if (!ok)
        printf("spawntest: FAIL %s: the child's fd 0 is not /dev/null\n", how);
    _exit(ok ? 0 : 1);
}

static void reap(pid_t pid)
{
    int st;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
        bad = 1;
}

static void by_posix_spawn(const char *how)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_init(&fa);
    int rn = open("/dev/null", O_RDONLY | O_CLOEXEC);
    posix_spawn_file_actions_adddup2(&fa, rn, 0);
    char *argv[] = { self, "child", (char *)how, 0 };
    pid_t pid;
    int r = posix_spawn(&pid, self, &fa, &at, argv, environ);
    if (r) { printf("spawntest: FAIL %s: posix_spawn %d\n", how, r); bad = 1; return; }
    reap(pid);
    if (close(rn) < 0) {
        printf("spawntest: FAIL %s: parent close(%d) errno %d\n", how, rn, errno);
        bad = 1;
    }
}

static void by_fork(const char *how)
{
    pid_t pid = fork();
    if (pid == 0) {
        int rn = open("/dev/null", O_RDONLY);
        if (dup2(rn, 0) < 0)
            _exit(1);
        if (rn != 0) close(rn);                 /* (GLib: g_clear_fd) */
        execl(self, self, "child", how, (char *)0);
        _exit(127);
    }
    reap(pid);
}

int main(int argc, char **argv)
{
    self = argv[0];
    if (argc > 2 && !strcmp(argv[1], "child")) { report(argv[2]); return 0; }
    setvbuf(stdout, 0, _IONBF, 0);
    by_posix_spawn("posix_spawn, fd0 open");
    by_fork("fork, fd0 open");
    close(0);
    by_posix_spawn("posix_spawn, fd0 closed");
    by_fork("fork, fd0 closed");
    if (bad)
        return 1;
    printf("spawntest: ok\n");
    return 0;
}
