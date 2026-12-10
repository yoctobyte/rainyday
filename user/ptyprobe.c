/* ptyprobe: a pty session set up as busybox's telnetd does it (ticket 0092), each step reported: the master
   (posix_openpt, grantpt, unlockpt, ptsname), vfork, in the child setsid, close 0, the slave opened WITHOUT
   TIOCSCTTY (a session leader without a controlling terminal: the open makes it its own), dup2 to 1 and 2,
   tcsetpgrp, tcgetattr/tcsetattr, then exec of sh. The parent reads the master till the shell is gone.
   Its findings to stdout (the child's to the file argv[1], written before its exec).
     cc -O2 -static -o ptyprobe user/ptyprobe.c */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int rep = open(argc > 1 ? argv[1] : "/tmp/ptyprobe.child", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) {
        printf("ptyprobe: master: %s\n", strerror(errno));
        return 1;
    }
    char name[64];
    snprintf(name, sizeof name, "%s", ptsname(m));
    printf("ptyprobe: slave %s\n", name);
    fflush(stdout);
    pid_t pid = vfork();
    if (pid < 0) {
        printf("ptyprobe: vfork: %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        char b[512];
        int n = 0;
        pid_t me = getpid(), sid = setsid();
        n += snprintf(b + n, sizeof b - (size_t)n, "setsid %d (pid %d)%s%s\n", (int)sid, (int)me,
                      sid < 0 ? ": " : "", sid < 0 ? strerror(errno) : "");
        close(0);
        int s = open(name, O_RDWR);
        n += snprintf(b + n, sizeof b - (size_t)n, "slave open %d%s%s\n", s, s < 0 ? ": " : "", s < 0 ? strerror(errno) : "");
        dup2(0, 1), dup2(0, 2);
        pid_t ts = tcgetsid(0);
        n += snprintf(b + n, sizeof b - (size_t)n, "its session %d%s%s\n", (int)ts, ts < 0 ? ": " : "", ts < 0 ? strerror(errno) : "");
        int r = tcsetpgrp(0, me);
        n += snprintf(b + n, sizeof b - (size_t)n, "tcsetpgrp %d%s%s\n", r, r ? ": " : "", r ? strerror(errno) : "");
        n += snprintf(b + n, sizeof b - (size_t)n, "foreground %d\n", (int)tcgetpgrp(0));
        struct termios t;
        r = tcgetattr(0, &t);
        if (!r) {
            t.c_lflag |= ECHO;
            t.c_oflag |= ONLCR;
            t.c_iflag |= ICRNL;
            t.c_iflag &= ~IXOFF;
            r = tcsetattr(0, TCSANOW, &t);
        }
        n += snprintf(b + n, sizeof b - (size_t)n, "termios %d\n", r);
        if (write(rep, b, (size_t)n) != n)
            _exit(3);
        execl("/bin/sh", "sh", "-c", "echo probe-shell-ran; tty", (char *)0);
        _exit(127);
    }
    char buf[4096];
    for (;;) {
        struct pollfd p = { m, POLLIN, 0 };
        if (poll(&p, 1, 5000) <= 0)
            break;
        ssize_t r = read(m, buf, sizeof buf);
        if (r <= 0) {
            printf("ptyprobe: master read %zd%s%s\n", r, r < 0 ? ": " : "", r < 0 ? strerror(errno) : "");
            break;
        }
        printf("ptyprobe: out: %.*s", (int)r, buf);
        if (buf[r - 1] != '\n')
            printf("\n");
    }
    int st = 0;
    waitpid(pid, &st, 0);
    printf("ptyprobe: shell status %#x\n", st);
    return 0;
}
