/* micetest: Linux's mousedev (ticket 0047). A uinput mouse (three
   buttons, side and extra, X, Y, wheel) and a uinput tablet (a button,
   absolute X and Y of 0..32767, as QEMU's and VirtualBox's USB tablets)
   are made; /proc/bus/input/devices lists the mouse with
   "Handlers=mouseN eventN"; readers of /dev/input/mice (two), the mouse's
   /dev/input/mouseN and /dev/psaux get PS/2 packets: motion with y up,
   big motion split at 127, buttons; the IntelliMouse knock (sample rates
   200, 100, 80) gives ID 3 and a wheel byte, the Explorer knock (200, 200,
   80) ID 4, the wheel in 4 bits and buttons 4 and 5; reset answers AA 00;
   the tablet's absolute moves become relative motion on the mix (on a
   1024 x 768 screen); an unplugged mouse ends its mouseN reader (ENODEV).
   Each packet is printed ("micetest: A 28 0a fb"), so the output can be
   compared with Linux's: the same binary passes there (Alpine's
   linux-lts 6.18, tools/micetest-linux.sh). Prints "micetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("micetest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); fails++; } } while (0)

static void emit(int fd, int type, int code, int value)
{
    struct input_event e = { .type = type, .code = code, .value = value };
    CHECK(write(fd, &e, sizeof e) == sizeof e, "write event");
}

static void syn(int fd) { emit(fd, EV_SYN, SYN_REPORT, 0); }

static int make(const char *name, int tablet)
{
    int fd = open("/dev/uinput", O_RDWR | O_NONBLOCK);
    if (fd < 0)
        return -1;
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    if (tablet) {
        ioctl(fd, UI_SET_EVBIT, EV_ABS);
        ioctl(fd, UI_SET_ABSBIT, ABS_X);
        ioctl(fd, UI_SET_ABSBIT, ABS_Y);
        for (int a = ABS_X; a <= ABS_Y; a++) {
            struct uinput_abs_setup s = { .code = a, .absinfo = { .minimum = 0, .maximum = 32767 } };
            ioctl(fd, UI_ABS_SETUP, &s);
        }
    } else {
        ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
        ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
        ioctl(fd, UI_SET_KEYBIT, BTN_SIDE);
        ioctl(fd, UI_SET_KEYBIT, BTN_EXTRA);
        ioctl(fd, UI_SET_EVBIT, EV_REL);
        ioctl(fd, UI_SET_RELBIT, REL_X);
        ioctl(fd, UI_SET_RELBIT, REL_Y);
        ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    }
    struct uinput_setup u = { .id = { BUS_VIRTUAL, 0x1234, tablet ? 0x5679 : 0x5678, 1 } };
    strcpy(u.name, name);
    if (ioctl(fd, UI_DEV_SETUP, &u) < 0 || ioctl(fd, UI_DEV_CREATE) < 0)
        return -1;
    usleep(200000);                     /* (Linux: udev-less devtmpfs makes the nodes) */
    return fd;
}

/* everything readable now, as hex; the bytes in out (up to max) */
static int drain(const char *who, int fd, unsigned char *out, int max)
{
    unsigned char b[64];
    int got = 0;
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 300) != 1)
            break;
        int n = (int)read(fd, b, sizeof b);
        if (n <= 0)
            break;
        printf("micetest: %s", who);
        for (int i = 0; i < n; i++) {
            printf(" %02x", b[i]);
            if (got < max)
                out[got] = b[i];
            got++;
        }
        printf("\n");
    }
    return got;
}

static int expect(const char *who, int fd, const unsigned char *want, int n)
{
    unsigned char got[64];
    int k = drain(who, fd, got, sizeof got);
    if (k != n || memcmp(got, want, n)) {
        printf("micetest: FAIL %s: %d bytes, not the %d expected:", who, k, n);
        for (int i = 0; i < n; i++)
            printf(" %02x", want[i]);
        printf("\n");
        fails++;
        return -1;
    }
    return 0;
}

/* a command to "the mouse", and its answer */
static void cmd(const char *who, int fd, const unsigned char *bytes, int n, const unsigned char *answer, int an)
{
    for (int i = 0; i < n; i++) {
        CHECK(write(fd, &bytes[i], 1) == 1, "%s: writing %02x", who, bytes[i]);
        unsigned char ack = 0xfa;
        if (i < n - 1)
            expect(who, fd, &ack, 1);
    }
    expect(who, fd, answer, an);
}

/* the mouse's line in /proc/bus/input/devices: its mouseN and eventN */
static int find(const char *name, int *mouse, int *event, char *bits, size_t bn)
{
    FILE *f = fopen("/proc/bus/input/devices", "r");
    if (!f)
        return -1;
    char line[512];
    int mine = 0, found = -1;
    bits[0] = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "N: Name=", 8))
            mine = strstr(line, name) != 0;
        if (mine && !strncmp(line, "H: Handlers=", 12)) {
            char *m = strstr(line, "mouse"), *e = strstr(line, "event");
            *mouse = m ? atoi(m + 5) : -1;
            *event = e ? atoi(e + 5) : -1;
            found = 0;
        }
        if (mine && !strncmp(line, "B: ", 3) && strlen(bits) + strlen(line) < bn)
            strcat(bits, line);
    }
    fclose(f);
    return found;
}

int main(void)
{
    int ui = make("micetest mouse", 0);
    if (ui < 0) {
        printf("micetest: FAIL /dev/uinput (errno %d)\n", errno);
        return 1;
    }
    int mn = -1, en = -1;
    char bits[1024];
    CHECK(find("micetest mouse", &mn, &en, bits, sizeof bits) == 0 && mn >= 0 && en >= 0,
          "/proc/bus/input/devices: the mouse with mouseN and eventN");
    printf("micetest: listed with mouse%d event%d\n%s", mn, en, bits);
    CHECK(strstr(bits, "B: EV=7\n") && strstr(bits, "B: REL=103\n") && strstr(bits, sizeof(long) == 4 ? "B: KEY=1f0000 0 0 0 0 0 0 0 0\n" : "B: KEY=1f0000 0 0 0 0\n"),
          "the mouse's bitmaps as Linux prints them");
    char path[64];
    snprintf(path, sizeof path, "/dev/input/mouse%d", mn);
    int a = open("/dev/input/mice", O_RDWR | O_NONBLOCK), b = open("/dev/input/mice", O_RDONLY | O_NONBLOCK);
    int c = open(path, O_RDWR | O_NONBLOCK), d = open("/dev/psaux", O_RDONLY | O_NONBLOCK);
    CHECK(a >= 0 && b >= 0 && c >= 0 && d >= 0, "opening mice (twice), %s, psaux", path);
    unsigned char junk[64];
    drain("(before)", a, junk, 64), drain("(before)", b, junk, 64), drain("(before)", c, junk, 64);
    drain("(before)", d, junk, 64);

    /* motion: right 10, down 5 (PS/2: y is up, so -5) */
    emit(ui, EV_REL, REL_X, 10), emit(ui, EV_REL, REL_Y, 5), syn(ui);
    static const unsigned char m1[] = { 0x28, 0x0a, 0xfb };
    expect("A", a, m1, 3), expect("B", b, m1, 3), expect("C", c, m1, 3), expect("D", d, m1, 3);
    /* a click: down, up */
    emit(ui, EV_KEY, BTN_LEFT, 1), syn(ui), emit(ui, EV_KEY, BTN_LEFT, 0), syn(ui);
    static const unsigned char m2[] = { 0x09, 0, 0, 0x08, 0, 0 };
    expect("A", a, m2, 6), expect("B", b, m2, 6), expect("C", c, m2, 6);
    /* big motion: in steps of 127 */
    emit(ui, EV_REL, REL_X, -300), syn(ui);
    static const unsigned char m3[] = { 0x18, 0x81, 0, 0x18, 0x81, 0, 0x18, 0xd2, 0 };
    expect("A", a, m3, 9), expect("C", c, m3, 9);
    drain("B", b, junk, 64), drain("D", d, junk, 64);

    /* the IntelliMouse knock on A: ID 3, then a wheel byte */
    static const unsigned char imps[] = { 0xf3, 200, 0xf3, 100, 0xf3, 80 }, ack[] = { 0xfa };
    cmd("A", a, imps, 6, ack, 1);
    static const unsigned char getid[] = { 0xf2 }, id3[] = { 0xfa, 3 }, id4[] = { 0xfa, 4 }, id0[] = { 0xfa, 0 };
    cmd("A", a, getid, 1, id3, 2);
    cmd("C", c, getid, 1, id0, 2);
    emit(ui, EV_REL, REL_WHEEL, 1), syn(ui);     /* (wheel up: dz -1) */
    static const unsigned char w1[] = { 0x08, 0, 0, 0xff }, w0[] = { 0x08, 0, 0 };
    expect("A", a, w1, 4), expect("B", b, w0, 3), expect("C", c, w0, 3);
    /* the Explorer knock on C: ID 4; the side button and the wheel in byte 4 */
    static const unsigned char imex[] = { 0xf3, 200, 0xf3, 200, 0xf3, 80 };
    cmd("C", c, imex, 6, ack, 1);
    cmd("C", c, getid, 1, id4, 2);
    emit(ui, EV_KEY, BTN_SIDE, 1), emit(ui, EV_REL, REL_WHEEL, -2), syn(ui);
    static const unsigned char x1[] = { 0x08, 0, 0, 0x12 };    /* side: bit 4; wheel +2 */
    static const unsigned char i1[] = { 0x0c, 0, 0, 0x02 };    /* IntelliMouse: side as middle */
    static const unsigned char p1[] = { 0x0c, 0, 0 };
    expect("C", c, x1, 4), expect("A", a, i1, 4), expect("B", b, p1, 3);
    emit(ui, EV_KEY, BTN_SIDE, 0), syn(ui);
    drain("A", a, junk, 64), drain("B", b, junk, 64), drain("C", c, junk, 64), drain("D", d, junk, 64);
    /* get info, then reset: back to plain PS/2 */
    static const unsigned char info[] = { 0xe9 }, infoa[] = { 0xfa, 0x60, 3, 200 };
    cmd("C", c, info, 1, infoa, 4);
    static const unsigned char reset[] = { 0xff }, reseta[] = { 0xfa, 0xaa, 0 };
    cmd("C", c, reset, 1, reseta, 3);
    cmd("C", c, getid, 1, id0, 2);
    /* poll (0xEB): the next packet after the acknowledgement */
    emit(ui, EV_REL, REL_X, 3), syn(ui);
    static const unsigned char pollc[] = { 0xeb }, polla[] = { 0xfa, 0x08, 3, 0 };
    cmd("C", c, pollc, 1, polla, 4);
    drain("A", a, junk, 64), drain("B", b, junk, 64), drain("D", d, junk, 64);

    /* a tablet: absolute moves on the mix as relative motion */
    int tab = make("micetest tablet", 1);
    CHECK(tab >= 0, "the tablet");
    int tm = -1, te = -1;
    CHECK(find("micetest tablet", &tm, &te, bits, sizeof bits) == 0 && tm >= 0, "the tablet's mouseN");
    printf("micetest: tablet listed with mouse%d event%d\n%s", tm, te, bits);
    int sx = 0, sy = 0;
    unsigned char t[256];
    emit(tab, EV_ABS, ABS_X, 16384), emit(tab, EV_ABS, ABS_Y, 16384), syn(tab);
    int k = drain("B", b, t, sizeof t);
    for (int i = 0; i + 2 < k; i += 3)
        sx += (signed char)t[i + 1], sy += (signed char)t[i + 2];
    printf("micetest: tablet to the middle: %d, %d\n", sx, sy);
    /* B's pointer began in the middle of 1024 x 768 (512, 384, y up from
       the bottom, as Linux); the mouse moved it right 10, down 5, left
       300, right 3: to 225, 379. The tablet's middle is 512, 384. */
    CHECK(sx == 512 - 225 && sy == 384 - 379, "tablet to the middle: %d, %d, not 287, 5", sx, sy);
    emit(tab, EV_ABS, ABS_X, 0), emit(tab, EV_ABS, ABS_Y, 32767), syn(tab);
    k = drain("B", b, t, sizeof t), sx = sy = 0;
    for (int i = 0; i + 2 < k; i += 3)
        sx += (signed char)t[i + 1], sy += (signed char)t[i + 2];
    CHECK(sx == -512 && sy == -384, "tablet to x 0, y max (screen 0, 0): %d, %d, not -512, -384", sx, sy);
    printf("micetest: tablet to x 0, y max: %d, %d\n", sx, sy);
    drain("A", a, junk, 64), drain("D", d, junk, 64);
    unsigned char none[1];
    CHECK(drain("C", c, none, 1) == 0, "the mouse's own reader got the tablet's motion");

    /* unplugged: its mouseN reader is ended; the mix stays */
    ioctl(ui, UI_DEV_DESTROY);
    usleep(200000);
    char x;
    errno = 0;
    CHECK(read(c, &x, 1) < 0 && errno == ENODEV, "reading a gone mouse: ENODEV");
    CHECK(read(a, &x, 1) < 0 && errno == EAGAIN, "the mix after a mouse went: EAGAIN");
    CHECK(find("micetest mouse", &mn, &en, bits, sizeof bits) < 0, "the gone mouse still listed");
    ioctl(tab, UI_DEV_DESTROY);
    if (!fails)
        printf("micetest: ok\n");
    return fails != 0;
}
