/* inputtest: Linux's input interfaces. A uinput device is made (keys A
   and B, relative X), shows up as /dev/input/eventN with its name, id and
   capabilities, and what is written to it is read from eventN in order;
   EVIOCGKEY shows a key held; the console keyboard's modes (KDSKBMODE);
   KDSIGACCEPT (SIGKILL refused) and Alt+Up from a uinput keyboard sending
   its signal (when the console has a screen); a grab takes the events from other readers;
   destroying it ends its readers (ENODEV) and its node.
   "inputtest ps2": also the PS/2 keyboard and mouse, by name, and then
   (after "inputtest: ready") an A typed and the mouse moved and clicked by
   whoever drives the machine (QEMU's monitor: sendkey a, mouse_move,
   mouse_button). "inputtest usb": the same with QEMU's USB keyboard and
   tablet, made by a userland driver (drivers/usbhid). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/keyboard.h>
#include <signal.h>
#include <linux/uinput.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("inputtest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)
/* (a bitmap is an array of longs: on a big-endian CPU a long's first bits are in its last byte) */
#define BYTE_OF(n) ((n) / 8 ^ (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? sizeof(long) - 1 : 0))
#define TEST_BIT(b, n) ((b)[BYTE_OF(n)] >> ((n) % 8) & 1)

static void emit(int fd, int type, int code, int value)
{
    struct input_event e = { .type = type, .code = code, .value = value };
    CHECK(write(fd, &e, sizeof e) == sizeof e, "write event %s", strerror(errno));
}

/* the next event, waiting up to ms */
static int next(int fd, struct input_event *e, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    if (poll(&p, 1, ms) != 1)
        return -1;
    return read(fd, e, sizeof *e) == sizeof *e ? 0 : -1;
}

static int expect(int fd, int type, int code, int value)
{
    struct input_event e;
    if (next(fd, &e, 1000) < 0) {
        printf("inputtest: FAIL no event (wanted %d %d %d)\n", type, code, value);
        fails++;
        return -1;
    }
    if (e.type != type || e.code != code || e.value != value) {
        printf("inputtest: FAIL got %d %d %d, wanted %d %d %d\n", e.type, e.code, e.value, type, code, value);
        fails++;
        return -1;
    }
    return 0;
}

/* the eventN with that name (its path in at, if given) */
static int find_at(const char *want, char *at)
{
    for (int i = 0; i < 32; i++) {
        char path[32], name[128] = "";
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        ioctl(fd, EVIOCGNAME(sizeof name), name);
        if (!strcmp(name, want)) {
            if (at)
                strcpy(at, path);
            return fd;
        }
        close(fd);
    }
    return -1;
}

static int find(const char *want) { return find_at(want, 0); }

static void uinput_part(void)
{
    int u = open("/dev/uinput", O_RDWR);
    CHECK(u >= 0, "open /dev/uinput %s", strerror(errno));
    if (u < 0)
        return;
    unsigned ver = 0;
    CHECK(ioctl(u, UI_GET_VERSION, &ver) == 0 && ver >= 5, "UI_GET_VERSION %u", ver);
    ioctl(u, UI_SET_EVBIT, EV_KEY);
    ioctl(u, UI_SET_KEYBIT, KEY_A);
    ioctl(u, UI_SET_KEYBIT, KEY_B);
    ioctl(u, UI_SET_EVBIT, EV_REL);
    ioctl(u, UI_SET_RELBIT, REL_X);
    CHECK(ioctl(u, UI_DEV_CREATE) < 0 && errno == EINVAL, "created without a name");
    struct uinput_setup s = { .id = { BUS_VIRTUAL, 0x1234, 0x5678, 3 } };
    strcpy(s.name, "rainyday inputtest");
    CHECK(ioctl(u, UI_DEV_SETUP, &s) == 0, "UI_DEV_SETUP %s", strerror(errno));
    CHECK(ioctl(u, UI_DEV_CREATE) == 0, "UI_DEV_CREATE %s", strerror(errno));
    char sys[32] = "";
    CHECK(ioctl(u, UI_GET_SYSNAME(sizeof sys), sys) > 0 && !strncmp(sys, "input", 5), "UI_GET_SYSNAME '%s'", sys);
    char path[64] = "";                 /* (inputN and eventN need not be the same N: by name) */
    int probe = -1;
    for (int i = 0; i < 50 && (probe = find_at("rainyday inputtest", path)) < 0; i++)
        usleep(20000);
    if (probe >= 0)
        close(probe);
    int fd = open(path, O_RDWR | O_NONBLOCK), fd2 = open(path, O_RDONLY | O_NONBLOCK);
    CHECK(fd >= 0 && fd2 >= 0, "open %s %s", path, strerror(errno));
    if (fd < 0 || fd2 < 0)
        return;

    char name[64] = "";
    CHECK(ioctl(fd, EVIOCGNAME(sizeof name), name) == (int)strlen("rainyday inputtest") + 1 &&
          !strcmp(name, "rainyday inputtest"), "EVIOCGNAME '%s'", name);
    struct input_id id;
    CHECK(ioctl(fd, EVIOCGID, &id) == 0 && id.bustype == BUS_VIRTUAL && id.vendor == 0x1234 &&
          id.product == 0x5678, "EVIOCGID");
    int v = 0;
    CHECK(ioctl(fd, EVIOCGVERSION, &v) == 0 && v == EV_VERSION, "EVIOCGVERSION %#x", v);
    unsigned char ev[8] = { 0 }, keys[KEY_MAX / 8 + 1] = { 0 }, rel[8] = { 0 };
    CHECK(ioctl(fd, EVIOCGBIT(0, sizeof ev), ev) == 8 && TEST_BIT(ev, EV_KEY) && TEST_BIT(ev, EV_REL) &&
          !TEST_BIT(ev, EV_ABS), "EVIOCGBIT(0) %#x", ev[0]);
    CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) == 96 && TEST_BIT(keys, KEY_A) && TEST_BIT(keys, KEY_B) &&
          !TEST_BIT(keys, KEY_C), "EVIOCGBIT(EV_KEY)");
    CHECK(ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel) == 8 && TEST_BIT(rel, REL_X) && !TEST_BIT(rel, REL_Y),
          "EVIOCGBIT(EV_REL)");

    struct input_event e;
    CHECK(read(fd, &e, sizeof e) < 0 && errno == EAGAIN, "read with nothing queued");
    emit(u, EV_KEY, KEY_A, 1);
    emit(u, EV_SYN, SYN_REPORT, 0);
    memset(keys, 0, sizeof keys);
    CHECK(ioctl(fd, EVIOCGKEY(sizeof keys), keys) > 0 && TEST_BIT(keys, KEY_A), "EVIOCGKEY: A not down");
    emit(u, EV_KEY, KEY_A, 0);
    emit(u, EV_REL, REL_X, 5);
    emit(u, EV_SYN, SYN_REPORT, 0);
    emit(u, EV_SYN, SYN_REPORT, 0);     /* an empty packet: not reported */
    emit(u, EV_KEY, KEY_C, 1);          /* not its key: dropped */
    for (int r = 0; r < 2; r++) {      /* fd read the key state: its queued keys went (as on Linux) */
        int f = r ? fd2 : fd;
        if (r)
            expect(f, EV_KEY, KEY_A, 1);
        expect(f, EV_SYN, SYN_REPORT, 0);
        expect(f, EV_KEY, KEY_A, 0);
        expect(f, EV_REL, REL_X, 5);
        expect(f, EV_SYN, SYN_REPORT, 0);
        CHECK(read(f, &e, sizeof e) < 0 && errno == EAGAIN, "more events than written (%d %d)", e.type, e.code);
    }

    CHECK(ioctl(fd, EVIOCGRAB, 1) == 0, "EVIOCGRAB %s", strerror(errno));
    CHECK(ioctl(fd2, EVIOCGRAB, 1) < 0 && errno == EBUSY, "second grab");
    emit(u, EV_KEY, KEY_B, 1);
    emit(u, EV_SYN, SYN_REPORT, 0);
    expect(fd, EV_KEY, KEY_B, 1);
    expect(fd, EV_SYN, SYN_REPORT, 0);
    CHECK(read(fd2, &e, sizeof e) < 0 && errno == EAGAIN, "grabbed events reached another reader");
    CHECK(ioctl(fd, EVIOCGRAB, 0) == 0, "ungrab");

    int clk = CLOCK_MONOTONIC;
    CHECK(ioctl(fd, EVIOCSCLOCKID, &clk) == 0, "EVIOCSCLOCKID");
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    emit(u, EV_KEY, KEY_B, 0);
    emit(u, EV_SYN, SYN_REPORT, 0);
    CHECK(next(fd, &e, 1000) == 0 && e.code == KEY_B && labs(e.input_event_sec - now.tv_sec) <= 1,
          "monotonic time %ld, now %ld", (long)e.input_event_sec, (long)now.tv_sec);

    CHECK(ioctl(u, UI_DEV_DESTROY) == 0, "UI_DEV_DESTROY");
    CHECK(read(fd, &e, sizeof e) < 0 && errno == ENODEV, "read after destroy: %s", strerror(errno));
    struct pollfd p = { fd, POLLIN, 0 };
    CHECK(poll(&p, 1, 0) == 1 && (p.revents & (POLLHUP | POLLERR)), "poll after destroy %#x", p.revents);
    CHECK(access(path, F_OK) < 0, "%s still there", path);
    close(fd);
    close(fd2);
    close(u);
}

/* a keyboard and a pointer by name (waiting up to 10 s for a driver to
   make them), then an A typed, the pointer moved and clicked */
static void devices_part(const char *kname, const char *mname)
{
    int kbd = -1, mouse = -1;
    for (int i = 0; i < 100 && (kbd < 0 || mouse < 0); i++) {
        if (kbd < 0)
            kbd = find(kname);
        if (mouse < 0)
            mouse = find(mname);
        if (kbd < 0 || mouse < 0)
            usleep(100000);
    }
    CHECK(kbd >= 0, "no keyboard device %s", kname);
    CHECK(mouse >= 0, "no pointer device %s", mname);
    if (kbd < 0 || mouse < 0)
        return;
    unsigned char keys[KEY_MAX / 8 + 1] = { 0 };
    ioctl(kbd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
    CHECK(TEST_BIT(keys, KEY_A) && TEST_BIT(keys, KEY_UP) && TEST_BIT(keys, KEY_LEFTMETA), "keyboard keys");
    /* where the pointer has a mousedev handler (mouseN in
       /proc/bus/input/devices: Rainyday; Linux with mousedev), its motion
       and click reach /dev/input/mice too, as PS/2 packets */
    int mice = -1, mmoved = 0, mclicked = 0;
    FILE *pf = fopen("/proc/bus/input/devices", "r");
    char line[512];
    int mine = 0, handler = 0;
    while (pf && fgets(line, sizeof line, pf)) {
        if (!strncmp(line, "N: Name=", 8))
            mine = strstr(line, mname) != 0;
        if (mine && !strncmp(line, "H: ", 3) && strstr(line, "mouse"))
            handler = 1;
    }
    if (pf)
        fclose(pf);
    if (handler) {
        mice = open("/dev/input/mice", O_RDONLY | O_NONBLOCK);
        CHECK(mice >= 0, "/dev/input/mice: %s", strerror(errno));
    }
    printf("inputtest: ready\n");
    fflush(stdout);
    struct input_event e;
    int a_down = 0, a_up = 0, moved = 0, clicked = 0;
    for (int i = 0; i < 400 && !(a_down && a_up && moved && clicked && (mice < 0 || (mmoved && mclicked))); i++) {
        struct pollfd p[2] = { { kbd, POLLIN, 0 }, { mouse, POLLIN, 0 } };
        unsigned char pk[3];
        while (mice >= 0 && read(mice, pk, 3) == 3) {
            mmoved |= pk[1] || pk[2];
            mclicked |= pk[0] & 1;
        }
        if (poll(p, 2, 100) <= 0)
            continue;
        while (read(kbd, &e, sizeof e) == sizeof e)
            if (e.type == EV_KEY && e.code == KEY_A)
                *(e.value ? &a_down : &a_up) = 1;
        while (read(mouse, &e, sizeof e) == sizeof e) {
            if ((e.type == EV_REL && (e.code == REL_X || e.code == REL_Y) && e.value)
                || (e.type == EV_ABS && (e.code == ABS_X || e.code == ABS_Y)))
                moved = 1;
            if (e.type == EV_KEY && e.code == BTN_LEFT && e.value)
                clicked = 1;
        }
    }
    CHECK(a_down && a_up, "key A (down %d up %d)", a_down, a_up);
    CHECK(moved, "mouse motion");
    CHECK(clicked, "mouse click");
    if (mice >= 0) {
        CHECK(mmoved && mclicked, "/dev/input/mice: motion %d, click %d", mmoved, mclicked);
        printf("inputtest: /dev/input/mice: motion and click\n");
        close(mice);
    }
}

/* the console keyboard's modes (KDSKBMODE): K_OFF while a display server
   reads evdev, and back */
static void kbmode_part(void)
{
    int t = open("/dev/console", O_RDWR | O_NOCTTY);
    if (t < 0)
        return;
    int old = -1, now = -1;
    if (ioctl(t, KDGKBMODE, &old) < 0 && errno == ENOTTY) {   /* (Linux with a serial console: no keyboard) */
        printf("inputtest: the console has no keyboard modes (skipped)\n");
        close(t);
        return;
    }
    CHECK(old == K_UNICODE, "KDGKBMODE %d", old);
    CHECK(ioctl(t, KDSKBMODE, K_OFF) == 0 && ioctl(t, KDGKBMODE, &now) == 0 && now == K_OFF, "K_OFF (%d)", now);
    CHECK(ioctl(t, KDSKBMODE, 7) < 0 && errno == EINVAL, "a mode that is none");
    CHECK(ioctl(t, KDSKBMODE, old) == 0, "back to %d", old);
    close(t);
}

/* KDSIGACCEPT: the keyboard's request for a console (Alt+Up) signals the
   process that asked, as systemd's kbrequest.target wants */
static volatile sig_atomic_t kbreq;
static void on_kbreq(int sig) { (void)sig; kbreq = 1; }

static void key(int u, int code, int value)
{
    struct input_event e[2] = { { .type = EV_KEY, .code = (unsigned short)code, .value = value },
                                { .type = EV_SYN, .code = SYN_REPORT } };
    if (write(u, e, sizeof e) != (ssize_t)sizeof e)
        fails++;
}

static void kbrequest_part(void)
{
    int t = open("/dev/console", O_RDWR | O_NOCTTY);
    if (t < 0)
        return;
    int mode;
    if (ioctl(t, KDGKBMODE, &mode) < 0) {
        close(t);
        return;                         /* (no keyboard: kbmode_part said so) */
    }
    signal(SIGUSR2, on_kbreq);
    CHECK(ioctl(t, KDSIGACCEPT, SIGKILL) < 0 && errno == EINVAL, "KDSIGACCEPT SIGKILL refused");
    CHECK(ioctl(t, KDSIGACCEPT, 0) < 0 && errno == EINVAL, "KDSIGACCEPT 0 refused");
    CHECK(ioctl(t, KDSIGACCEPT, SIGUSR2) == 0, "KDSIGACCEPT %s", strerror(errno));
    struct kbentry ke = { .kb_table = 8, .kb_index = KEY_UP };
    CHECK(ioctl(t, KDGKBENT, &ke) == 0 && ke.kb_value == K(KT_SPEC, 11), "Alt+Up in the keymap: %#x", ke.kb_value);
    int u = open("/dev/uinput", O_RDWR);
    if (u < 0) {
        close(t);
        return;
    }
    ioctl(u, UI_SET_EVBIT, EV_KEY);
    ioctl(u, UI_SET_KEYBIT, KEY_LEFTALT);
    ioctl(u, UI_SET_KEYBIT, KEY_UP);
    struct uinput_setup s = { .id = { BUS_VIRTUAL, 0x1234, 0x5679, 1 } };
    strcpy(s.name, "rainyday kbrequest");
    if (ioctl(u, UI_DEV_SETUP, &s) == 0 && ioctl(u, UI_DEV_CREATE) == 0) {
        usleep(50000);
        key(u, KEY_LEFTALT, 1);
        key(u, KEY_UP, 1);
        key(u, KEY_UP, 0);
        key(u, KEY_LEFTALT, 0);
        for (int i = 0; i < 50 && !kbreq; i++)
            usleep(20000);
        if (kbreq)
            printf("inputtest: Alt+Up signalled the process that asked\n");
        else if (access("/dev/fb0", F_OK) == 0)
            CHECK(0, "no signal for Alt+Up, though the console has a screen");
        else
            printf("inputtest: no Alt+Up signal (the console has no screen: keys go nowhere)\n");
        ioctl(u, UI_DEV_DESTROY);
    }
    close(u);
    close(t);
}

/* ACPI's power button: QEMU's system_powerdown presses it (the host does,
   once this says it is ready) */
static void power_part(void)
{
    int fd = -1;
    for (int i = 0; i < 100 && (fd = find("Power Button")) < 0; i++)
        usleep(20000);
    CHECK(fd >= 0, "a Power Button device");
    if (fd < 0)
        return;
    unsigned char keys[KEY_MAX / 8 + 1] = { 0 };
    CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0 && (keys[KEY_POWER / 8] >> (KEY_POWER % 8) & 1),
          "it has KEY_POWER");
    printf("inputtest: ready\n");
    int down = 0, up = 0;
    for (int t = 0; t < 1000 && !(down && up); t++) {
        struct input_event e;
        while (read(fd, &e, sizeof e) == (ssize_t)sizeof e)
            if (e.type == EV_KEY && e.code == KEY_POWER) {
                if (e.value == 1)
                    down = 1;
                else if (e.value == 0 && down)
                    up = 1;
            }
        usleep(20000);
    }
    CHECK(down && up, "KEY_POWER pressed and released (%d %d)", down, up);
    close(fd);
}

/* ACPI's lid (tests/acpi/power.asl: shut): a "Lid Switch" with SW_LID, on */
static void lid_part(void)
{
    int fd = find("Lid Switch");
    CHECK(fd >= 0, "a Lid Switch device");
    if (fd < 0)
        return;
    unsigned char sw[SW_MAX / 8 + 1] = { 0 }, has[SW_MAX / 8 + 1] = { 0 };
    CHECK(ioctl(fd, EVIOCGBIT(EV_SW, sizeof has), has) >= 0 && (has[0] & 1), "it has SW_LID");
    CHECK(ioctl(fd, EVIOCGSW(sizeof sw), sw) >= 0 && (sw[0] & 1), "SW_LID on: the lid shut");
    printf("inputtest: the lid, shut\n");
    close(fd);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    kbmode_part();
    kbrequest_part();
    uinput_part();
    if (argc > 1 && !strcmp(argv[1], "ps2"))
        devices_part("AT Translated Set 2 keyboard", "PS/2 Generic Mouse");
    if (argc > 1 && !strcmp(argv[1], "usb"))      /* QEMU's usb-kbd and usb-tablet, through a driver */
        devices_part("QEMU USB Keyboard", "QEMU USB Tablet");
    if (argc > 2 && !strcmp(argv[2], "lid"))
        lid_part();
    if (argc > 1 && !strcmp(argv[1], "power"))
        power_part();
    if (!fails)
        printf("inputtest: ok\n");
    return fails != 0;
}
