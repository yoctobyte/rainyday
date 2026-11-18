/* Rainyday: advisory file locks. POSIX record locks (ranges, conflicts between
   processes, F_GETLK, release on close and on exit, F_SETLKW waiting), OFD
   locks and flock (held by the open file, kept across fork).
   Prints "locktest: ok".   locktest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
static char path[256];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("locktest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int lk(int fd, int cmd, short type, off_t start, off_t len)
{
    struct flock fl;
    memset(&fl, 0, sizeof fl);
    fl.l_type = type;
    fl.l_whence = SEEK_SET;
    fl.l_start = start;
    fl.l_len = len;
    return fcntl(fd, cmd, &fl);
}

/* in a child: try a lock, exit 0 if granted, 1 if refused with EAGAIN */
static int child_try(int cmd, short type, off_t start, off_t len)
{
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(path, O_RDWR);
        int r = lk(fd, cmd, type, start, len);
        _exit(r == 0 ? 0 : errno == EAGAIN ? 1 : 2);
    }
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 3;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    snprintf(path, sizeof path, "%s/locktest.dat", argc > 1 ? argv[1] : "/tmp");
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    check("open", fd >= 0);
    check("write", write(fd, "0123456789", 10) == 10);

    /* POSIX: a write lock on 0..9 refuses others, a read lock on 20.. shares */
    check("F_SETLK write 0..9", lk(fd, F_SETLK, F_WRLCK, 0, 10) == 0);
    check("F_SETLK read 20..", lk(fd, F_SETLK, F_RDLCK, 20, 0) == 0);
    check("other: write 5..6 refused", child_try(F_SETLK, F_WRLCK, 5, 2) == 1);
    check("other: read 5 refused", child_try(F_SETLK, F_RDLCK, 5, 1) == 1);
    check("other: write 10..19 granted", child_try(F_SETLK, F_WRLCK, 10, 10) == 0);
    check("other: read 30 granted", child_try(F_SETLK, F_RDLCK, 30, 1) == 0);
    check("other: write 1000 refused", child_try(F_SETLK, F_WRLCK, 1000, 1) == 1);

    /* F_GETLK reports the holder */
    pid_t pid = fork();
    if (pid == 0) {
        int f2 = open(path, O_RDWR);
        struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 3, .l_len = 1 };
        int ok = fcntl(f2, F_GETLK, &fl) == 0 && fl.l_type == F_WRLCK && fl.l_pid == getppid() &&
                 fl.l_start == 0 && fl.l_len == 10;
        fl.l_type = F_WRLCK, fl.l_start = 12, fl.l_len = 1;
        ok = ok && fcntl(f2, F_GETLK, &fl) == 0 && fl.l_type == F_UNLCK;
        _exit(!ok);
    }
    int st;
    waitpid(pid, &st, 0);
    check("F_GETLK", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* unlocking the middle splits the lock */
    check("unlock 3..5", lk(fd, F_SETLK, F_UNLCK, 3, 3) == 0);
    check("other: write 4 granted after split", child_try(F_SETLK, F_WRLCK, 4, 1) == 0);
    check("other: write 7 still refused", child_try(F_SETLK, F_WRLCK, 7, 1) == 1);

    /* closing any descriptor for the file drops the process's POSIX locks */
    int dup_fd = open(path, O_RDONLY);
    close(dup_fd);
    check("other: write 0 granted after close", child_try(F_SETLK, F_WRLCK, 0, 1) == 0);

    /* F_SETLKW waits for a holder to go (the holder exits after 0.3 s) */
    pid = fork();
    if (pid == 0) {
        int f2 = open(path, O_RDWR);
        lk(f2, F_SETLK, F_WRLCK, 0, 0);
        usleep(300000);
        _exit(0);
    }
    usleep(100000);
    double t0 = now();
    check("F_SETLKW", lk(fd, F_SETLKW, F_WRLCK, 0, 0) == 0);
    double waited = now() - t0;
    check("F_SETLKW waited for the exit", waited > 0.1 && waited < 3);
    waitpid(pid, &st, 0);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    /* OFD locks: owned by the open file; a second open in the same process conflicts */
    int a = open(path, O_RDWR), b = open(path, O_RDWR);
    check("OFD lock a", lk(a, F_OFD_SETLK, F_WRLCK, 0, 0) == 0);
    check("OFD lock b refused", lk(b, F_OFD_SETLK, F_WRLCK, 0, 0) == -1 && errno == EAGAIN);
    check("POSIX lock vs OFD refused", lk(fd, F_SETLK, F_RDLCK, 0, 1) == -1 && errno == EAGAIN);
    close(a);
    check("OFD lock b after a's close", lk(b, F_OFD_SETLK, F_WRLCK, 0, 0) == 0);
    close(b);

    /* flock: whole file, held by the open file, shared through fork */
    a = open(path, O_RDONLY);
    b = open(path, O_RDONLY);
    check("flock a EX", flock(a, LOCK_EX | LOCK_NB) == 0);
    check("flock b EX refused", flock(b, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK);
    check("flock b SH refused", flock(b, LOCK_SH | LOCK_NB) == -1 && errno == EWOULDBLOCK);
    check("POSIX lock unaffected by flock", lk(fd, F_SETLK, F_WRLCK, 0, 0) == 0);
    pid = fork();
    if (pid == 0) {                     /* the child shares a's open file: its lock */
        close(a);                       /* not the last close: the lock stays */
        _exit(0);
    }
    waitpid(pid, &st, 0);
    check("flock kept after a child's close", flock(b, LOCK_SH | LOCK_NB) == -1);
    check("flock a to SH", flock(a, LOCK_SH | LOCK_NB) == 0);
    check("flock b SH shared", flock(b, LOCK_SH | LOCK_NB) == 0);
    check("flock a back to EX refused", flock(a, LOCK_EX | LOCK_NB) == -1);
    check("flock b UN", flock(b, LOCK_UN) == 0);
    check("flock a EX", flock(a, LOCK_EX | LOCK_NB) == 0);
    close(a);
    check("flock b EX after a's close", flock(b, LOCK_EX | LOCK_NB) == 0);
    close(b);

    /* a lock needs the right access mode */
    a = open(path, O_RDONLY);
    check("write lock on a read-only fd", lk(a, F_SETLK, F_WRLCK, 0, 1) == -1 && errno == EBADF);
    close(a);
    close(fd);
    unlink(path);
    if (!bad)
        printf("locktest: ok\n");
    return bad;
}
