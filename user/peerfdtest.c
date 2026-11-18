/* Rainyday: SO_PEERPIDFD gives the peer of a unix socket as a pidfd (a new
   descriptor, never 0 while 0 is taken; it signals the peer), and an
   option without an answer here (SO_PEERSEC) fails with ENOPROTOOPT
   rather than "0, success". zbus (glycin, GTK's image loading) takes the
   int it gets for SO_PEERPIDFD as its own descriptor and closes it: an
   answer of 0 closed the program's stdin, or whatever had fd 0 then.
   Prints "peerfdtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

static int fail(const char *what)
{
    printf("peerfdtest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

int main(void)
{
    int sv[2];
    if (fcntl(0, F_GETFD) < 0 && open("/dev/null", O_RDONLY) != 0)
        return fail("fd 0 for the test");
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return fail("socketpair");
    pid_t c = fork();
    if (c == 0) {                       /* the peer: its end from now on */
        close(sv[0]);
        char b;
        if (read(sv[1], &b, 1) < 0)
            _exit(1);
        _exit(0);
    }
    close(sv[1]);                       /* (the peer is still the creator: as on Linux) */
    int pfd = -1;
    socklen_t len = sizeof pfd;
    if (getsockopt(sv[0], SOL_SOCKET, SO_PEERPIDFD, &pfd, &len) < 0)
        return fail("SO_PEERPIDFD");
    if (pfd <= 2 || len != sizeof pfd)
        return fail("SO_PEERPIDFD: not a new descriptor");
    if (!(fcntl(pfd, F_GETFD) & FD_CLOEXEC))
        return fail("SO_PEERPIDFD: not close-on-exec");
    if (syscall(SYS_pidfd_send_signal, pfd, 0, 0, 0) < 0)
        return fail("SO_PEERPIDFD: not a pidfd of a live process");
    close(pfd);
    if (fcntl(0, F_GETFD) < 0)
        return fail("fd 0 gone");
    char lbl[64];
    len = sizeof lbl;
    if (getsockopt(sv[0], SOL_SOCKET, 31 /* SO_PEERSEC */, lbl, &len) == 0 || errno != ENOPROTOOPT)
        return fail("SO_PEERSEC: not ENOPROTOOPT");
    if (write(sv[0], "x", 1) != 1)
        return fail("write");
    waitpid(c, 0, 0);
    printf("peerfdtest: ok\n");
    return 0;
}
