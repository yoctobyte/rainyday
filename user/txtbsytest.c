/* Rainyday: ETXTBSY. A program that is running cannot be opened for writing
   or truncated (reading is fine); a file open for writing cannot be run;
   once the program has ended, or the writer has closed, both work again.
   A running program whose file is removed keeps running. Prints
   "txtbsytest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("txtbsytest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* a copy of this program, its writing descriptor left open */
static int copy_self(const char *path)
{
    int in = open("/proc/self/exe", O_RDONLY);
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    ssize_t k;
    while (in >= 0 && out >= 0 && (k = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)k) != k)
            break;
    close(in);
    return out;
}

/* start the copy; it waits for a byte on a pipe, then exits 5 */
static pid_t start(const char *path, int *go)
{
    int pfd[2];
    if (pipe(pfd) < 0)
        exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[1]);
        char fd[16];
        snprintf(fd, sizeof fd, "%d", pfd[0]);
        execl(path, "txtbsy-child", "wait", fd, (char *)0);
        _exit(errno == ETXTBSY ? 99 : 127);
    }
    close(pfd[0]);
    *go = pfd[1];
    usleep(100000);                     /* (let it get going) */
    return pid;
}

static int finish(pid_t pid, int go)
{
    if (write(go, "x", 1) != 1 && errno != EPIPE)    /* (gone already: exec failed) */
        return -1;
    close(go);
    int st;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

int main(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "wait") == 0) {
        char c;
        if (read(atoi(argv[2]), &c, 1) != 1)
            return 1;
        return 5;
    }
    signal(SIGPIPE, SIG_IGN);
    char path[64];
    snprintf(path, sizeof path, "%s/txtbsy.%d", access("/var/tmp", W_OK) == 0 ? "/var/tmp" : "/tmp",
             getpid());

    /* open for writing: it cannot run */
    int w = copy_self(path);
    check("copy", w >= 0);
    int go;
    pid_t pid = start(path, &go);
    check("not while open for writing", finish(pid, go) == 99);
    close(w);

    /* running: no writing, no truncating; reading is fine */
    pid = start(path, &go);
    errno = 0;
    check("open for writing", open(path, O_WRONLY) == -1 && errno == ETXTBSY);
    check("open read-write", open(path, O_RDWR) == -1 && errno == ETXTBSY);
    check("open truncating", open(path, O_WRONLY | O_TRUNC) == -1 && errno == ETXTBSY);
    check("truncate", truncate(path, 0) == -1 && errno == ETXTBSY);
    int r = open(path, O_RDONLY);
    check("open for reading", r >= 0);
    close(r);
    check("it ran", finish(pid, go) == 5);

    /* ended: writing works again */
    w = open(path, O_WRONLY);
    check("open for writing after", w >= 0);
    close(w);

    /* removed while running: it keeps running */
    pid = start(path, &go);
    check("unlink", unlink(path) == 0);
    check("runs on", finish(pid, go) == 5);

    if (!bad)
        printf("txtbsytest: ok\n");
    return bad;
}
