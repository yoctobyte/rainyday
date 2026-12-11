#define _GNU_SOURCE
/* ttyhosttest: /dev/tty-host (ticket 0089), a pty a userland driver serves
   as a device's tty: named /dev/ttyACMn, packet mode on its master, the
   tty's termios and DTR/RTS changes reported (TIOCPKT_IOCTL), the
   device's lines set through the master, the tty kept for the next opener,
   the name gone with the master. Also packet mode on a plain pty, and a
   plain pty still without modem lines. Run as root. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <unistd.h>

#define TTYHOST_ALIAS 0x54E0
#ifndef TIOCPKT_IOCTL
#define TIOCPKT_IOCTL 64
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("ttyhosttest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", errno); fails++; } } while (0)

/* one master read (waiting up to 1 s); its length, the bytes in buf */
static int mread(int m, unsigned char *buf, int n)
{
    struct pollfd p = { m, POLLIN, 0 };
    if (poll(&p, 1, 1000) <= 0)
        return -1;
    return (int)read(m, buf, (size_t)n);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int m = open("/dev/tty-host", O_RDWR | O_NONBLOCK);
    CHECK(m >= 0, "open /dev/tty-host");
    if (m < 0)
        return 1;
    char prefix[16] = "ttyACM";
    int n = ioctl(m, TTYHOST_ALIAS, prefix);
    CHECK(n >= 0, "TTYHOST_ALIAS");
    CHECK(ioctl(m, TTYHOST_ALIAS, prefix) < 0 && errno == EBUSY, "a second name");
    char path[32];
    snprintf(path, sizeof path, "/dev/ttyACM%d", n);
    struct stat st;
    CHECK(stat(path, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 166 && minor(st.st_rdev) == (unsigned)n &&
          (st.st_mode & 0777) == 0660 && st.st_gid == 20, "%s: char 166:%d 0660 group 20", path, n);
    int pkt = -1;
    CHECK(ioctl(m, TIOCGPKT, &pkt) == 0 && pkt == 1, "packet mode on (%d)", pkt);

    int s = open(path, O_RDWR | O_NOCTTY);
    CHECK(s >= 0, "open %s", path);
    unsigned char b[64];
    struct termios t;
    CHECK(tcgetattr(s, &t) == 0, "tcgetattr");
    cfmakeraw(&t);
    cfsetspeed(&t, B921600);
    CHECK(tcsetattr(s, TCSANOW, &t) == 0, "tcsetattr");
    int r = mread(m, b, sizeof b);
    CHECK(r == 1 && b[0] == TIOCPKT_IOCTL, "termios change reported (%d, %d)", r, r > 0 ? b[0] : -1);
    struct termios mt;
    CHECK(tcgetattr(m, &mt) == 0 && cfgetospeed(&mt) == B921600 && !(mt.c_lflag & ICANON), "the master sees the new termios");

    /* data: device -> program, program -> device */
    CHECK(write(m, "hello", 5) == 5, "master write");
    memset(b, 0, sizeof b);
    struct pollfd ps = { s, POLLIN, 0 };
    CHECK(poll(&ps, 1, 1000) == 1 && read(s, b, sizeof b) == 5 && !memcmp(b, "hello", 5), "the program reads the device's bytes");
    CHECK(write(s, "xy", 2) == 2, "slave write");
    r = mread(m, b, sizeof b);
    CHECK(r == 3 && b[0] == 0 && b[1] == 'x' && b[2] == 'y', "the driver reads 0 then the data (%d)", r);

    /* modem lines */
    int bits = TIOCM_DTR;
    CHECK(ioctl(s, TIOCMBIS, &bits) == 0, "TIOCMBIS DTR");
    r = mread(m, b, sizeof b);
    CHECK(r == 1 && b[0] == TIOCPKT_IOCTL, "DTR reported (%d)", r);
    int got = 0;
    CHECK(ioctl(m, TIOCMGET, &got) == 0 && (got & TIOCM_DTR) && !(got & TIOCM_RTS), "the master sees DTR (%#x)", got);
    bits = TIOCM_CAR | TIOCM_DSR | TIOCM_DTR;
    CHECK(ioctl(m, TIOCMSET, &bits) == 0, "the master sets the device's lines");
    got = 0;
    CHECK(ioctl(s, TIOCMGET, &got) == 0 && got == (TIOCM_CAR | TIOCM_DSR | TIOCM_DTR), "the program sees DTR, DCD, DSR (%#x)", got);
    bits = TIOCM_CAR;
    CHECK(ioctl(s, TIOCMBIC, &bits) == 0 && ioctl(s, TIOCMGET, &got) == 0 && (got & TIOCM_CAR), "the program cannot drop DCD");
    r = mread(m, b, sizeof b);
    CHECK(r < 0, "no report for a change that changed nothing (%d)", r);

    /* the program goes and comes back: no EIO for the driver */
    close(s);
    CHECK(read(m, b, sizeof b) < 0 && errno == EAGAIN, "after the program closed it: EAGAIN, not EIO");
    s = open(path, O_RDWR | O_NOCTTY);
    CHECK(s >= 0, "opened again");
    close(s);

    /* a plain pty: packet mode by request, no modem lines, no name */
    int p = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(p >= 0 && grantpt(p) == 0 && unlockpt(p) == 0, "posix_openpt");
    int on = 1;
    CHECK(ioctl(p, TIOCPKT, &on) == 0, "TIOCPKT on a plain pty");
    int ps2 = open(ptsname(p), O_RDWR | O_NOCTTY);
    CHECK(ps2 >= 0, "its slave");
    CHECK(write(ps2, "z", 1) == 1, "plain slave write");
    r = mread(p, b, sizeof b);
    CHECK(r == 2 && b[0] == 0 && b[1] == 'z', "plain pty in packet mode: 0 then data (%d)", r);
    CHECK(ioctl(ps2, TIOCMGET, &got) < 0 && errno == ENOTTY, "a plain pty has no modem lines");
    CHECK(ioctl(p, TTYHOST_ALIAS, prefix) < 0 && errno == ENOTTY, "a plain pty gets no name");
    close(ps2);
    close(p);

    /* another master through this one (a confined driver's way to one per device) */
    int m2 = ioctl(m, 0x54E1, O_NONBLOCK | O_CLOEXEC);
    CHECK(m2 >= 0 && ioctl(m2, TIOCGPKT, &pkt) == 0 && pkt == 1, "TTYHOST_NEW");
    int n2 = m2 >= 0 ? ioctl(m2, TTYHOST_ALIAS, prefix) : -1;
    CHECK(n2 >= 0 && n2 != n, "its own name (%d, %d)", n, n2);
    CHECK(ioctl(p = posix_openpt(O_RDWR), 0x54E1, 0) < 0 && errno == ENOTTY, "not through a plain pty");
    close(p);
    if (m2 >= 0)
        close(m2);

    /* the driver goes: the name with it */
    close(m);
    CHECK(stat(path, &st) < 0 && errno == ENOENT, "%s gone with the master", path);
    CHECK(open(path, O_RDWR | O_NOCTTY) < 0, "and cannot be opened");
    if (fails)
        return 1;
    printf("ttyhosttest: ok\n");
    return 0;
}
