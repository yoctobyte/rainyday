/* Rainyday: Magic SysRq's files (ticket 0062), as root (units run so):
   - /proc/sys/kernel/sysrq reads 176 (Linux distributions' default), takes
     an integer, refuses text; a user may not write it
   - /proc/sysrq-trigger: root only (a user: EACCES); "t" lists every task
     (this one among them, in the kernel log), "w" the blocked ones
   (The keyboard's Alt+SysRq and the serial BREAK: tools/sysrqcheck.sh.)
   Prints "sysrqtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("sysrqtest: FAIL %s (errno %d)\n", what, errno);
        bad++;
    }
}

static int put(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    long r = write(fd, s, strlen(s));
    int e = errno;
    close(fd);
    errno = e;
    return r == (long)strlen(s) ? 0 : -1;
}

static int get(const char *path, char *b, int n)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int k = (int)read(fd, b, n - 1);
    close(fd);
    b[k > 0 ? k : 0] = 0;
    return k;
}

static char logbuf[1 << 17];

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    const char *ctl = "/proc/sys/kernel/sysrq", *trig = "/proc/sysrq-trigger";
    char b[64];
    check("sysrq reads", get(ctl, b, sizeof b) > 0);
    int was = atoi(b);
    check("sysrq default 176", was == 176);
    check("sysrq takes 1", put(ctl, "1\n") == 0 && get(ctl, b, sizeof b) > 0 && atoi(b) == 1);
    check("sysrq refuses text", put(ctl, "all") < 0 && errno == EINVAL);
    snprintf(b, sizeof b, "%d", was);
    put(ctl, b);

    pid_t c = fork();
    if (c == 0) {
        if (setresuid(1000, 1000, 1000) < 0)
            _exit(2);
        int e1 = open(trig, O_WRONLY) < 0 && errno == EACCES;
        int e2 = open(ctl, O_WRONLY) < 0 && errno == EACCES;
        _exit(e1 && e2 ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    check("a user may not trigger or set it", WIFEXITED(st) && WEXITSTATUS(st) == 0);

    klogctl(5, 0, 0);                   /* (the log cleared: what follows is ours) */
    check("trigger t", put(trig, "t") == 0);
    check("trigger w", put(trig, "w") == 0);
    int n = klogctl(3, logbuf, sizeof logbuf - 1);
    logbuf[n > 0 ? n : 0] = 0;
    char me[64];
    snprintf(me, sizeof me, "%-5d", getpid());
    char *t = strstr(logbuf, "sysrq: tasks\n");
    check("t: the list in the log", t != 0);
    check("t: this task in it", t && strstr(t, me) && strstr(t, "sysrqtest"));
    check("w: the blocked list", strstr(logbuf, "sysrq: tasks in uninterruptible sleep") != 0);
    if (bad)
        printf("%s\n", logbuf);
    else
        printf("sysrqtest: ok\n");
    return bad != 0;
}
