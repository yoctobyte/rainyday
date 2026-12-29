/* pipesztest: F_GETPIPE_SZ and F_SETPIPE_SZ (systemd's test-fiber-ops
   asks for 1 byte: a page, as Linux rounds it). The pipe then holds that
   much: a nonblocking write past it is EAGAIN; poll says no room; less
   than it holds is EBUSY. A read waiting as its writer exits gets the
   end of file, though SIGCHLD comes with it. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static void on_chld(int s) { (void)s; }

int main(void)
{
    int p[2], e = 0;
    static char b[65536];
    if (pipe2(p, O_NONBLOCK) < 0)
        return 1;
    long def = fcntl(p[0], F_GETPIPE_SZ);
    if (def != 65536) {
        printf("pipesztest: FAIL the default size %ld (want 65536)\n", def);
        e = 1;
    }
    long r = fcntl(p[1], F_SETPIPE_SZ, 1);
    if (r != 4096 || fcntl(p[0], F_GETPIPE_SZ) != 4096) {
        printf("pipesztest: FAIL F_SETPIPE_SZ 1: %ld errno %d (want 4096)\n", r, errno);
        e = 1;
    }
    r = fcntl(p[1], F_SETPIPE_SZ, 5000);
    if (r != 8192) {
        printf("pipesztest: FAIL F_SETPIPE_SZ 5000: %ld (want 8192)\n", r);
        e = 1;
    }
    fcntl(p[1], F_SETPIPE_SZ, 4096);
    long w = write(p[1], b, sizeof b);
    long w2 = write(p[1], b, 1);
    struct pollfd pf = { p[1], POLLOUT, 0 };
    int pr = poll(&pf, 1, 0);
    if (w != 4096 || w2 != -1 || errno != EAGAIN || pr != 0) {
        printf("pipesztest: FAIL a 4096-byte pipe took %ld, then %ld (errno %d), poll %d\n", w, w2, errno, pr);
        e = 1;
    }
    if (read(p[0], b, 100) != 100 || (r = fcntl(p[1], F_SETPIPE_SZ, 4096)) != 4096) {
        printf("pipesztest: FAIL setting the size it has: %ld\n", r);
        e = 1;
    }
    {
        int q[2];
        if (pipe(q) == 0) {
            if (write(q[1], b, 10000) != 10000)
                return 1;
            r = fcntl(q[1], F_SETPIPE_SZ, 4096);
            if (r != -1 || errno != EBUSY) {
                printf("pipesztest: FAIL shrinking under what it holds: %ld errno %d (want EBUSY)\n", r, errno);
                e = 1;
            }
        }
    }
    if (fcntl(open("/dev/null", O_RDONLY), F_GETPIPE_SZ) != -1 || errno != EBADF) {
        printf("pipesztest: FAIL F_GETPIPE_SZ on a file: errno %d (want EBADF)\n", errno);
        e = 1;
    }
    /* the writer exits while the read waits, a SIGCHLD handler without
       SA_RESTART: the end of file, not EINTR (Linux closes the files
       before the signal; dnsmasq's lease helper) */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_chld;
        sigaction(SIGCHLD, &sa, 0);
        int q[2];
        pipe(q);
        pid_t c = fork();
        if (c == 0) {
            close(q[0]);
            usleep(100000);
            _exit(0);
        }
        close(q[1]);
        long r = read(q[0], b, 16);
        if (r != 0) {
            printf("pipesztest: FAIL a read as the writer exits: %ld errno %d (want 0)\n", r, errno);
            e = 1;
        }
        waitpid(c, 0, 0);
        close(q[0]);
    }
    /* /proc/sys/fs/pipe-max-size taken (root): a page, then an
       unprivileged user's new pipe holds a page and may not grow past it
       (EPERM), as Linux (LTP's fcntl35); left out where not root */
    FILE *mf = fopen("/proc/sys/fs/pipe-max-size", "r");
    int oldmax = 0;
    if (mf && fscanf(mf, "%d", &oldmax) != 1)
        oldmax = 0;
    if (mf)
        fclose(mf);
    mf = oldmax > 0 && getuid() == 0 ? fopen("/proc/sys/fs/pipe-max-size", "w") : 0;
    if (mf) {
        int ok = fprintf(mf, "4096\n") > 0;
        ok &= fclose(mf) == 0;
        pid_t c = fork();
        if (c == 0) {
            if (setuid(65534) < 0)
                _exit(2);
            int u[2];
            if (pipe(u) < 0)
                _exit(3);
            int sz = fcntl(u[1], F_GETPIPE_SZ);
            int r = fcntl(u[1], F_SETPIPE_SZ, 65536);
            _exit(sz == 4096 && r == -1 && errno == EPERM ? 0 : 4);
        }
        int st = 0;
        waitpid(c, &st, 0);
        mf = fopen("/proc/sys/fs/pipe-max-size", "w");
        if (mf) {
            fprintf(mf, "%d\n", oldmax);
            fclose(mf);
        }
        if (!ok || !WIFEXITED(st) || WEXITSTATUS(st)) {
            printf("pipesztest: FAIL pipe-max-size not taken for an unprivileged user (%d)\n", WEXITSTATUS(st));
            e = 1;
        }
    }
    /* /proc/sys/fs/pipe-user-pages-soft (root): past it an unprivileged
       user's new pipe holds 2 pages and may not grow (EPERM), as Linux
       (LTP's pipe15); left out where not root */
    mf = getuid() == 0 ? fopen("/proc/sys/fs/pipe-user-pages-soft", "r") : 0;
    int oldsoft = -1;
    if (mf && fscanf(mf, "%d", &oldsoft) != 1)
        oldsoft = -1;
    if (mf)
        fclose(mf);
    if (oldsoft >= 0 && (mf = fopen("/proc/sys/fs/pipe-user-pages-soft", "w"))) {
        int ok = fprintf(mf, "32\n") > 0;
        ok &= fclose(mf) == 0;
        pid_t c = fork();
        if (c == 0) {
            if (setuid(65534) < 0)
                _exit(2);
            int u[3][2];
            for (int i = 0; i < 3; i++)
                if (pipe(u[i]) < 0)
                    _exit(3);
            int big = fcntl(u[1][1], F_GETPIPE_SZ), small = fcntl(u[2][1], F_GETPIPE_SZ);
            int r = fcntl(u[2][1], F_SETPIPE_SZ, 65536);
            _exit(big == 65536 && small == 8192 && r == -1 && errno == EPERM ? 0 : 4);
        }
        int st = 0;
        waitpid(c, &st, 0);
        mf = fopen("/proc/sys/fs/pipe-user-pages-soft", "w");
        if (mf) {
            fprintf(mf, "%d\n", oldsoft);
            fclose(mf);
        }
        if (!ok || !WIFEXITED(st) || WEXITSTATUS(st)) {
            printf("pipesztest: FAIL pipe-user-pages-soft not taken (%d)\n", WEXITSTATUS(st));
            e = 1;
        }
    }
    if (!e)
        printf("pipesztest: ok\n");
    return e;
}
