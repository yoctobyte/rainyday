/* Rainyday: /proc/self/exe is the program on the mount it was run from
   (ticket 0191; crun). This program, cloned by open_tree, the clone made
   read-only, run from there by execveat: its /proc/self/exe's statfs says
   read-only; run by its name, not. The program unlinked: /proc/self/exe
   still opens it. Needs root. Prints "exemnttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int ro(void)
{
    struct statvfs s;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC), r = fd >= 0 && fstatvfs(fd, &s) == 0 ? (s.f_flag & ST_RDONLY) != 0 : -1;
    close(fd);
    return r;
}

static int run(int how)                 /* the child's exit code */
{
    pid_t p = fork();
    if (p == 0) {
        char *av[] = { "exemnttest", how == 2 ? "gone" : "child", 0 }, *ev[] = { 0 };
        if (how == 0)
            execve("/proc/self/exe", av, ev);
        if (how == 1) {
            int fd = (int)syscall(428, AT_FDCWD, "/proc/self/exe", 1 | O_CLOEXEC);  /* open_tree, OPEN_TREE_CLONE */
            uint64_t at[4] = { 1 /* MOUNT_ATTR_RDONLY */, 0, 1 << 18 /* MS_PRIVATE */, 0 };
            if (fd < 0 || syscall(442, fd, "", 0x1000, at, sizeof at) != 0)         /* mount_setattr */
                _exit(90);
            syscall(SYS_execveat, fd, "", av, ev, 0x1000 /* AT_EMPTY_PATH */);
        }
        if (how == 2) {
            char b[65536];
            int in = open("/proc/self/exe", O_RDONLY), out = open("/tmp/exemnt.copy", O_CREAT | O_WRONLY | O_TRUNC, 0755);
            for (ssize_t n; (n = read(in, b, sizeof b)) > 0;)
                if (write(out, b, (size_t)n) != n)
                    _exit(92);
            close(in), close(out);
            execve("/tmp/exemnt.copy", av, ev);
        }
        _exit(91);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "child"))
        return ro() == 1 ? 11 : 10;
    if (argc > 1) {
        struct stat s;
        unlink("/tmp/exemnt.copy");
        return stat("/proc/self/exe", &s) == 0 && s.st_nlink == 0 && ro() >= 0 ? 12 : 13;
    }
    int a = run(0), b = run(1), c = run(2);
    if (a != 10 || b != 11 || c != 12) {
        printf("exemnttest: FAILED: by name %d (10), by a read-only clone %d (11), unlinked %d (12)\n", a, b, c);
        return 1;
    }
    printf("exemnttest: ok\n");
    return 0;
}
