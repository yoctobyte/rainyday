/* Rainyday: consoles (virtual terminals). /dev/tty2 and /dev/tty3 are
   terminals of their own: a session on each, their own foreground group;
   what a display server sets on one (KDSETMODE, KDSKBMODE, VT_SETMODE) stays
   with it and is undone when its last file closes. VT_OPENQRY names a free
   one, VT_GETSTATE the shown one and the open ones. A second serial port
   (QEMU: a second -serial) is on no console until moved there through
   /sys/class/tty/ttyS1/rainyday_console; then what console 3 writes goes out
   on it (the test writes VTTEST-ON-TTYS1; vttest.sh looks for it).
   Prints "vttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/mount.h>

#define KDSETMODE 0x4B3A
#define VT_ACTIVATE 0x5606
#define KDGETMODE 0x4B3B
#define KDSKBMODE 0x4B45
#define KDGKBMODE 0x4B44
#define VT_OPENQRY 0x5600
#define VT_GETMODE 0x5601
#define VT_SETMODE 0x5602
#define VT_GETSTATE 0x5603

struct vt_mode { char mode, waitv; short relsig, acqsig, frsig; };

static int fail(const char *what)
{
    printf("vttest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

/* a child: a session on /dev/ttyN, its controlling terminal; exits 0 when
   TIOCGSID there names it */
static int session_on(const char *path)
{
    pid_t c = fork();
    if (c == 0) {
        setsid();
        int fd = open(path, O_RDWR);
        pid_t sid = -1;
        if (fd < 0 || ioctl(fd, TIOCGSID, &sid) < 0 || sid != getpid())
            _exit(1);
        _exit(0);
    }
    int st;
    return waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static int write_file(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1;
    close(fd);
    return r;
}

int main(void)
{
    if (!session_on("/dev/tty2") || !session_on("/dev/tty3"))
        return fail("a session on tty2 and on tty3");

    int a = open("/dev/tty2", O_RDWR | O_NOCTTY), b = open("/dev/tty3", O_RDWR | O_NOCTTY);
    if (a < 0 || b < 0)
        return fail("open tty2, tty3");
    int q = 0;
    if (ioctl(a, VT_OPENQRY, &q) < 0 || q != 4)
        return fail("VT_OPENQRY: not 4 (1 has the console, 2 and 3 are open)");
    unsigned short st[3];
    if (ioctl(a, VT_GETSTATE, st) < 0 || st[0] != 1 || (st[2] & 0x0E) != 0x0E)
        return fail("VT_GETSTATE: 1 shown, 1..3 open");

    /* what one sets is its own */
    int kd = -1, kb = -1;
    if (ioctl(a, KDSKBMODE, 4) < 0 || ioctl(b, KDGKBMODE, &kb) < 0 || kb != 3)
        return fail("KDSKBMODE on tty2 reached tty3");
    if (ioctl(a, KDSETMODE, 1) < 0 || ioctl(a, KDGETMODE, &kd) < 0 || kd != 1)
        return fail("KDSETMODE KD_GRAPHICS on tty2");
    if (ioctl(b, KDGETMODE, &kd) < 0 || kd != 0)
        return fail("KD_GRAPHICS on tty2 reached tty3");
    struct vt_mode m = { 1, 0, 10, 12, 0 }, back;
    if (ioctl(a, VT_SETMODE, &m) < 0 || ioctl(a, VT_GETMODE, &back) < 0 || back.mode != 1 || back.relsig != 10)
        return fail("VT_SETMODE, VT_GETMODE");
    if (ioctl(b, VT_GETMODE, &back) < 0 || back.mode != 0)
        return fail("VT_SETMODE on tty2 reached tty3");
    close(a);                           /* the last file on tty2: undone */
    a = open("/dev/tty2", O_RDWR | O_NOCTTY);
    if (a < 0 || ioctl(a, KDGETMODE, &kd) < 0 || kd != 0 || ioctl(a, KDGKBMODE, &kb) < 0 || kb != 3 ||
        ioctl(a, VT_GETMODE, &back) < 0 || back.mode != 0)
        return fail("closing tty2 did not undo KD_GRAPHICS, K_OFF, VT_PROCESS");

    /* a user holding the console's descriptor, not its terminal, changes
       nothing (the second audit): Linux's CAP_SYS_TTY_CONFIG or ctty */
    pid_t u = fork();
    if (u == 0) {
        if (setgid(1000) < 0 || setuid(1000) < 0)
            _exit(1);
        if (ioctl(a, KDSETMODE, 1) != -1 || errno != EPERM || ioctl(a, KDSKBMODE, 4) != -1 || errno != EPERM)
            _exit(2);
        struct vt_mode um = { 1, 0, 10, 12, 0 };
        if (ioctl(a, VT_SETMODE, &um) != -1 || errno != EPERM || ioctl(a, VT_ACTIVATE, 2) != -1 || errno != EPERM)
            _exit(3);
        int k = -1;
        _exit(ioctl(a, KDGETMODE, &k) == 0 ? 0 : 4);    /* (asking: anyone's) */
    }
    int ust;
    waitpid(u, &ust, 0);
    if (!WIFEXITED(ust) || WEXITSTATUS(ust))
        return fail("a user's console descriptor changed the console");

    /* a second serial port, moved to console 3 */
    if (access("/sys/class", F_OK) != 0 && mount("sysfs", "/sys", "sysfs", 0, 0) < 0)
        return fail("mount sysfs");
    {                                   /* the kernel's consoles (systemd's getty generator reads them) */
        char buf[16] = "";
        FILE *f = fopen("/sys/class/tty/console/active", "r");
        if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "tty0\n") != 0)
            return fail("/sys/class/tty/console/active is not tty0");
        fclose(f);
    }
    if (access("/dev/ttyS1", F_OK) == 0) {
        char buf[16] = "";
        FILE *f = fopen("/sys/class/tty/ttyS1/rainyday_console", "r");
        if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "0\n") != 0)
            return fail("ttyS1 on a console from the start");
        fclose(f);
        if (open("/dev/ttyS1", O_RDWR | O_NOCTTY) >= 0 || errno != ENXIO)
            return fail("ttyS1 on no console: open not ENXIO");
        if (write_file("/sys/class/tty/ttyS1/rainyday_console", "3\n") < 0)
            return fail("moving ttyS1 to console 3");
        if (write(b, "VTTEST-ON-TTYS1\n", 16) != 16)
            return fail("writing on tty3");
        int s1 = open("/dev/ttyS1", O_RDWR | O_NOCTTY);
        struct stat;
        if (s1 < 0)
            return fail("open ttyS1 once on console 3");
        close(s1);
        if (write_file("/sys/class/tty/ttyS1/rainyday_console", "0\n") < 0)
            return fail("taking ttyS1 off again");
        printf("vttest: ttyS1 moved to console 3 and back\n");
    }
    close(a);
    close(b);
    printf("vttest: ok\n");
    return 0;
}
