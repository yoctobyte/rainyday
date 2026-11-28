/* Rainyday: watching the mount table as systemd does (ticket 0070).
   libmount's monitor is an epoll holding /proc/self/mountinfo (edge-
   triggered); systemd's event loop is an epoll holding that epoll and a
   pidfd of the mount helper. When the helper mounts and exits, the change
   must be seen no later than the exit: systemd fails the mount unit
   ("Mount process finished, but there is no mount") otherwise. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("mntwatchtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static void round_(int ev, int n)
{
    int mi = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    int inner = epoll_create1(EPOLL_CLOEXEC), outer = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event e = { .events = ev, .data.u32 = 1 };
    check("watch mountinfo", mi >= 0 && epoll_ctl(inner, EPOLL_CTL_ADD, mi, &e) == 0);
    struct epoll_event got[4];
    /* (the first look reports the file as it is: taken, as libmount does) */
    epoll_wait(inner, got, 4, 0);
    e.events = EPOLLIN;
    e.data.u32 = 1;
    check("nest", epoll_ctl(outer, EPOLL_CTL_ADD, inner, &e) == 0);
    char dir[64];
    snprintf(dir, sizeof dir, "/tmp/mntwatch.%d", n);
    mkdir(dir, 0755);
    pid_t pid = fork();
    if (pid == 0) {
        usleep(2000 * (n % 4));
        _exit(mount("tmpfs", dir, "tmpfs", 0, 0) == 0 ? 0 : 1);
    }
    int pfd = (int)syscall(SYS_pidfd_open, pid, 0);
    e.events = EPOLLIN;
    e.data.u32 = 2;
    check("watch pid", pfd >= 0 && epoll_ctl(outer, EPOLL_CTL_ADD, pfd, &e) == 0);
    int seen = 0, exited = 0;
    for (int tries = 0; !exited && tries < 50; tries++) {
        int k = epoll_wait(outer, got, 4, 1000);
        for (int i = 0; i < k; i++) {
            if (got[i].data.u32 == 1) {
                struct epoll_event in[4];
                if (epoll_wait(inner, in, 4, 0) > 0)
                    seen = 1;           /* (libmount's mnt_monitor_next_change) */
            } else if (got[i].data.u32 == 2) {
                exited = 1;
            }
        }
    }
    char what[64];
    snprintf(what, sizeof what, "change before exit (events %#x, round %d)", ev, n);
    check(what, exited && seen);
    /* told once: nothing more until the next change */
    snprintf(what, sizeof what, "told once (events %#x)", ev);
    check(what, epoll_wait(outer, got, 4, 0) == 1 && got[0].data.u32 == 2);
    waitpid(pid, 0, 0);
    umount2(dir, MNT_DETACH);
    rmdir(dir);
    close(pfd);
    close(outer);
    close(inner);
    close(mi);
}

int main(void)
{
    for (int n = 0; n < 8; n++) {
        round_(EPOLLIN | EPOLLET, n);
        round_(EPOLLPRI | EPOLLERR | EPOLLET, n);
    }
    if (!bad)
        printf("mntwatchtest: ok\n");
    return bad;
}
