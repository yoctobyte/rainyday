/* Rainyday: unix sockets and terminals check who is asking (ticket 0027).
   As a user (uid 1000 when started as root):
     - connect and sendto need write permission on the socket file: a
       0400 socket is EACCES, a 0600 (0200) one connects (sends)
     - a pty slave is the opener's, group tty (5), mode 0620
     - TIOCSPGRP: only of one's controlling terminal, in one's session, to
       a group of that session: another session's group is EPERM, a group
       that does not exist ESRCH, one's own and a new one of the session
       work; through the master the same (EPERM), and from outside the
       session ENOTTY (before: any group, then ^C signalled it)
     - TIOCSCTTY: another session's terminal is EPERM, with arg 1 too;
       through a write-only descriptor EPERM
     - a background group's TIOCSPGRP gets SIGTTOU (EINTR) when it does not
       ignore it, and works when it does (as Linux's tty_check_change)
   As root, first (skipped when not root, as on the host):
     - TIOCSCTTY with arg 1 takes it, and the old session loses it
     - VT_SETMODE (VT_PROCESS) on /dev/tty4 is let go when its owner exits,
       though the console stays open (before: its pid kept, a later
       process with that pid got the release signal). Linux keeps the mode
       until a switch finds the owner gone: rainyday's own behaviour.
   Prints "ttyperm: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define VT_GETMODE 0x5601
#define VT_SETMODE 0x5602
struct vt_mode_k { char mode, waitv; short relsig, acqsig, frsig; };

static int bad;
static const char *base = "/tmp";    /* (root: one uid 1000 may write in) */

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("ttyperm: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* ---- unix socket files ---- */

static void sockets(void)
{
    char dir[64];
    snprintf(dir, sizeof dir, "%s/ttypermXXXXXX", base);
    if (!mkdtemp(dir)) {
        check("mkdtemp", 0);
        return;
    }
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/stream", dir);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    check("bind, listen", l >= 0 && bind(l, (void *)&a, sizeof a) == 0 && listen(l, 4) == 0);
    check("chmod 0400", chmod(a.sun_path, 0400) == 0);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    errno = 0;
    check("connect to a 0400 socket: EACCES", connect(c, (void *)&a, sizeof a) < 0 && errno == EACCES);
    close(c);
    check("chmod 0600", chmod(a.sun_path, 0600) == 0);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    check("connect to a 0600 socket", connect(c, (void *)&a, sizeof a) == 0);
    close(c);
    close(l);
    unlink(a.sun_path);

    snprintf(a.sun_path, sizeof a.sun_path, "%s/dgram", dir);
    int d = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("bind dgram", d >= 0 && bind(d, (void *)&a, sizeof a) == 0);
    check("chmod 0400", chmod(a.sun_path, 0400) == 0);
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    errno = 0;
    check("sendto a 0400 socket: EACCES", sendto(s, "x", 1, 0, (void *)&a, sizeof a) < 0 && errno == EACCES);
    errno = 0;
    check("connect a datagram socket to it: EACCES", connect(s, (void *)&a, sizeof a) < 0 && errno == EACCES);
    check("chmod 0200", chmod(a.sun_path, 0200) == 0);
    check("sendto a 0200 socket", sendto(s, "y", 1, 0, (void *)&a, sizeof a) == 1);
    char b;
    check("and it came", recv(d, &b, 1, MSG_DONTWAIT) == 1 && b == 'y');
    close(s);
    close(d);
    unlink(a.sun_path);
    rmdir(dir);
}

/* ---- ptys ---- */

static int pty(char *name, size_t n)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m) || ptsname_r(m, name, n)) {
        check("posix_openpt, unlockpt, ptsname", 0);
        return -1;
    }
    return m;
}

/* devpts's gid= and mode= as mounted (a Linux host may say mode=600);
   rainyday's are Linux's usual gid=5,mode=620 */
static void devpts_opts(unsigned *gid, unsigned *mode)
{
    *gid = 5;
    *mode = 0620;
    FILE *f = fopen("/proc/mounts", "r");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        if (!strstr(line, " devpts "))
            continue;
        char *o = strstr(line, "gid=");
        if (o)
            *gid = (unsigned)strtoul(o + 4, 0, 10);
        o = strstr(line, ",mode=");
        if (o)
            *mode = (unsigned)strtoul(o + 6, 0, 8);
        break;
    }
    if (f)
        fclose(f);
}

static void pty_mode(void)
{
    char name[64];
    int m = pty(name, sizeof name);
    if (m < 0)
        return;
    struct stat st;
    check("stat the slave", stat(name, &st) == 0);
    check("the slave is the opener's", st.st_uid == geteuid());
    unsigned gid, mode;
    devpts_opts(&gid, &mode);
    check("the slave's group is tty (5)", st.st_gid == gid);
    check("the slave's mode is 0620", (st.st_mode & 07777) == mode);
    close(m);
}

static void wait_byte(int fd)
{
    char c;
    if (read(fd, &c, 1) != 1)
        _exit(99);
}

/* a child that does fn's checks; its failures counted here */
static void reap(pid_t c, const char *what)
{
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("ttyperm: FAIL %s: child status %#x\n", what, st);
        fflush(stdout);
        bad = 1;
    }
}

/* C: a session whose controlling terminal is the pty; then the parent and
   a third process D try what they must not. root: D takes it with arg 1 */
static void sessions(int root)
{
    char name[64];
    int m = pty(name, sizeof name);
    if (m < 0)
        return;
    int ready[2], go[2];
    if (pipe(ready) || pipe(go)) {
        check("pipe", 0);
        return;
    }
    pid_t outside = getpgrp();
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        bad = 0;
        signal(SIGTTOU, SIG_IGN);       /* (as a shell: it sets groups from the background) */
        setsid();
        int s = open(name, O_RDWR | O_NOCTTY);
        check("C: open the slave", s >= 0);
        check("C: TIOCSCTTY", ioctl(s, TIOCSCTTY, 0) == 0);
        check("C: its own group", tcsetpgrp(s, getpgrp()) == 0);
        errno = 0;
        check("C: another session's group: EPERM", tcsetpgrp(s, outside) < 0 && errno == EPERM);
        int32_t g = outside;
        errno = 0;
        check("C: another session's group through the master: EPERM",
              ioctl(m, TIOCSPGRP, &g) < 0 && errno == EPERM);
        errno = 0;
        check("C: a group that is not there: ESRCH", tcsetpgrp(s, 0x3ffffff0) < 0 && errno == ESRCH);
        int sync[2];
        if (pipe(sync))
            _exit(98);
        pid_t gpid = fork();
        if (gpid == 0) {
            setpgid(0, 0);
            if (write(sync[1], "x", 1) != 1)
                _exit(1);
            pause();
            _exit(0);
        }
        wait_byte(sync[0]);
        check("C: a new group of the session", tcsetpgrp(s, gpid) == 0 && tcgetpgrp(s) == gpid);
        check("C: and back", tcsetpgrp(s, getpgrp()) == 0);
        kill(gpid, SIGKILL);
        waitpid(gpid, 0, 0);
        if (write(ready[1], "r", 1) != 1)
            _exit(97);
        wait_byte(go[0]);
        if (root) {
            errno = 0;
            check("C: lost it to D", tcgetpgrp(s) < 0 && errno == ENOTTY);
        } else {
            check("C: still has it", tcgetpgrp(s) == getpgrp());
        }
        fflush(stdout);
        _exit(bad);
    }
    wait_byte(ready[0]);
    int32_t g = outside;
    errno = 0;
    check("outside the session, TIOCSPGRP through the master: ENOTTY",
          ioctl(m, TIOCSPGRP, &g) < 0 && errno == ENOTTY);
    pid_t d = fork();
    if (d == 0) {
        bad = 0;
        setsid();
        int s = open(name, O_RDWR | O_NOCTTY);
        check("D: open the slave", s >= 0);
        errno = 0;
        check("D: TIOCSCTTY of C's terminal: EPERM", ioctl(s, TIOCSCTTY, 0) < 0 && errno == EPERM);
        if (root) {
            check("D: TIOCSCTTY 1 as root takes it", ioctl(s, TIOCSCTTY, 1) == 0);
            check("D: and it is D's", tcgetpgrp(s) == getpgrp());
        } else {
            errno = 0;
            check("D: TIOCSCTTY 1 as a user: EPERM", ioctl(s, TIOCSCTTY, 1) < 0 && errno == EPERM);
        }
        fflush(stdout);
        _exit(bad);
    }
    reap(d, "D");
    check("go", write(go[1], "g", 1) == 1);
    reap(c, "C");
    close(m);
    close(ready[0]);
    close(ready[1]);
    close(go[0]);
    close(go[1]);
}

/* ---- VT_SETMODE's owner ---- */

static void vt_owner(void)
{
    int t = open("/dev/tty4", O_RDWR | O_NOCTTY);
    struct vt_mode_k vm;
    if (t < 0 || ioctl(t, VT_GETMODE, &vm) < 0) {
        printf("ttyperm: VT_SETMODE owner: skipped (no /dev/tty4)\n");
        if (t >= 0)
            close(t);
        return;
    }
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        int u = open("/dev/tty4", O_RDWR | O_NOCTTY);
        struct vt_mode_k p = { 1, 0, SIGUSR1, SIGUSR2, 0 };     /* VT_PROCESS */
        _exit(u >= 0 && ioctl(u, VT_SETMODE, &p) == 0 ? 0 : 1);
    }
    reap(c, "VT_SETMODE in a child");
    memset(&vm, 0x55, sizeof vm);
    check("VT_GETMODE", ioctl(t, VT_GETMODE, &vm) == 0);
    check("the owner gone, the console is VT_AUTO again", vm.mode == 0 && vm.relsig == 0);
    close(t);
}

static volatile sig_atomic_t got_ttou;
static void on_ttou(int s) { (void)s; got_ttou = 1; }

/* a session on a pty (the parent's pgrp in front); a child in a group of
   its own, in the background, tries TIOCSPGRP */
static void background(void)
{
    char name[64];
    int m = pty(name, sizeof name);
    if (m < 0)
        return;
    pid_t c = fork();
    if (c == 0) {
        setsid();
        int w = open(name, O_WRONLY | O_NOCTTY);
        if (w < 0 || ioctl(w, TIOCSCTTY, 0) == 0 || errno != EPERM)
            _exit(1);                   /* a write-only descriptor: not as a user */
        close(w);
        int s = open(name, O_RDWR);
        if (s < 0 || ioctl(s, TIOCSCTTY, 0) < 0)
            _exit(2);
        pid_t g = fork();
        if (g == 0) {
            setpgid(0, 0);
            pid_t me = getpid();
            struct sigaction sa;
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = on_ttou;
            sigaction(SIGTTOU, &sa, 0);
            if (tcsetpgrp(s, me) == 0 || errno != EINTR || !got_ttou)
                _exit(3);               /* stopped: not changed */
            if (tcgetpgrp(s) == me)
                _exit(4);
            signal(SIGTTOU, SIG_IGN);
            if (tcsetpgrp(s, me) < 0 || tcgetpgrp(s) != me)
                _exit(5);               /* ignored: as a shell does */
            _exit(0);
        }
        int st;
        if (g < 0 || waitpid(g, &st, 0) != g || !WIFEXITED(st))
            _exit(6);
        _exit(WEXITSTATUS(st) ? 10 + WEXITSTATUS(st) : 0);
    }
    reap(c, "background TIOCSPGRP / write-only TIOCSCTTY");
    close(m);
}

int main(void)
{
    if (getuid() == 0) {
        sessions(1);
        vt_owner();
        base = "/tmp/ttyperm-u";
        mkdir(base, 0777);
        chmod(base, 01777);
        if (setgid(1000) || setuid(1000)) {
            printf("ttyperm: FAIL setuid 1000\n");
            return 1;
        }
    } else {
        printf("ttyperm: root parts (TIOCSCTTY 1, VT_SETMODE owner): skipped\n");
    }
    sockets();
    pty_mode();
    sessions(0);
    background();
    if (!bad)
        printf("ttyperm: ok\n");
    rmdir("/tmp/ttyperm-u");
    return bad;
}
