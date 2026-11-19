/* Rainyday x86-64: the PS/2 keyboard and mouse (the i8042 controller's two
   ports). The keyboard types into the console: the controller translates
   to scan code set 1; the layout is US. Keys become the bytes a Linux
   console sends: DEL for backspace, ESC [ A for up, ESC [ 3 ~ for delete,
   and so on. Both are input devices too (/dev/input/eventN): the
   keyboard's keys as Linux key codes, the mouse's motion and buttons. */
#include <stdint.h>
#include "asm/io.h"
#include "irq.h"
#include "screen.h"
#include "../../tty.h"
#include "../../dev/input.h"
#include "../../kprintf.h"

#define DATA 0x60
#define CTRL 0x64                       /* read: status; write: a command */

/* scan codes 0x00..0x39 */
static const char plain[] =
    "\0\033" "1234567890-=" "\177\t" "qwertyuiop[]" "\r\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char shifted[] =
    "\0\033" "!@#$%^&*()_+" "\177\t" "QWERTYUIOP{}" "\r\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";

static int shift, ctrl, alt, caps, numlock, e0, skip;
static struct input_dev *kbd_dev, *mouse_dev;

/* Linux key codes: set 1's scan codes are the codes, 0x01..0x58; the E0
   ones, 0x1C..0x5D, from this table (0: none) */
static const uint8_t e0_key[0x5E] = {
    [0x1C] = 96,  [0x1D] = 97,  [0x35] = 98,  [0x37] = 99,  [0x38] = 100, [0x47] = 102,
    [0x48] = 103, [0x49] = 104, [0x4B] = 105, [0x4D] = 106, [0x4F] = 107, [0x50] = 108,
    [0x51] = 109, [0x52] = 110, [0x53] = 111, [0x5B] = 125, [0x5C] = 126, [0x5D] = 127,
};

static void key_event(uint8_t sc, int ext, int up)
{
    int code = ext ? (sc < sizeof e0_key ? e0_key[sc] : 0) : (sc <= 0x58 ? sc : 0);
    if (!code)
        return;
    input_event(kbd_dev, EV_KEY, code, !up);
    input_sync(kbd_dev);
    if (tty_kbmode() == K_MEDIUMRAW && screen_active())  /* (codes over 127 do not occur here) */
        tty_keyboard_input((char)(code | (up ? 0x80 : 0)));
}

static void send(const char *s)
{
    while (*s)
        tty_keyboard_input(*s++);
}

/* the keypad's keys (without Num Lock) and their grey twins, 0x47..0x53 */
static const char *const nav[13] = {
    "\033[1~", "\033[A", "\033[5~", "-", "\033[D", "", "\033[C", "+",
    "\033[4~", "\033[B", "\033[6~", "\033[2~", "\033[3~",
};

static const char *const fkey[12] = {
    "\033[[A", "\033[[B", "\033[[C", "\033[[D", "\033[[E", "\033[17~",
    "\033[18~", "\033[19~", "\033[20~", "\033[21~", "\033[23~", "\033[24~",
};

static void key(uint8_t sc)
{
    if (tty_kbmode() == K_RAW && screen_active())
        tty_keyboard_input((char)sc);  /* (and the rest as usual: evdev, the shift state) */
    if (skip) {                         /* the rest of Pause's sequence */
        skip--;
        return;
    }
    if (sc == 0xE0) {
        e0 = 1;
        return;
    }
    if (sc == 0xE1) {
        skip = 5;
        return;
    }
    int up = sc & 0x80, ext = e0;
    sc &= 0x7F;
    e0 = 0;
    if (!(ext && (sc == 0x2A || sc == 0x36)))       /* (not the made-up shifts) */
        key_event(sc, ext, up);
    if (!screen_active() || tty_kbmode() == K_RAW || tty_kbmode() == K_MEDIUMRAW || tty_kbmode() == K_OFF)
        return;                         /* no screen (its console is elsewhere), or not characters */
    switch (sc) {
    case 0x2A: case 0x36:
        if (!ext)                       /* (E0 2A: a shift the controller made up) */
            shift = !up;
        return;
    case 0x1D:
        ctrl = !up;
        return;
    case 0x38:
        alt = !up;
        return;
    case 0x3A:
        caps ^= !up;
        return;
    case 0x45:
        if (!ext)
            numlock ^= !up;
        return;
    }
    if (up)
        return;
    if (ext) {
        if (sc == 0x1C)
            send("\r");
        else if (sc == 0x35)
            send("/");
        else if (sc >= 0x47 && sc <= 0x53)
            send(nav[sc - 0x47]);
        return;
    }
    if (sc >= 0x47 && sc <= 0x53) {
        if (numlock) {
            char s[2] = {"789-456+1230."[sc - 0x47], 0};
            send(s);
        } else {
            send(nav[sc - 0x47]);
        }
        return;
    }
    if ((sc >= 0x3B && sc <= 0x44) || sc == 0x57 || sc == 0x58) {
        int n = sc <= 0x44 ? sc - 0x3B : sc - 0x57 + 10;   /* F1..F12: 0..11 */
        if (alt)                        /* Alt+Fn (and Ctrl+Alt+Fn): console n + 1 */
            tty_switch(n + 1);
        else
            send(fkey[n]);
        return;
    }
    if (sc >= sizeof plain - 1)
        return;
    char c = (shift ? shifted : plain)[sc];
    if (!c)
        return;
    if (caps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        c ^= 0x20;
    if (ctrl) {
        if ((c >= '@' && c <= '_') || (c >= 'a' && c <= 'z'))
            c &= 0x1F;
        else if (c == ' ' || c == '2')
            c = 0;
        else if (c == '/' || c == '?')
            c = 0x1F;
    }
    if (alt)
        tty_keyboard_input('\033');
    tty_keyboard_input(c);
}

/* the mouse's 3-byte packets: buttons and signs, then X and Y motion */
static uint8_t packet[3];
static int got;

static void mouse_byte(uint8_t b)
{
    if (got == 0 && !(b & 0x08))        /* (bit 3 is always set: out of step) */
        return;
    packet[got++] = b;
    if (got < 3)
        return;
    got = 0;
    uint8_t f = packet[0];
    if (f & 0xC0)                       /* overflowed */
        return;
    int dx = packet[1] - ((f << 4) & 0x100), dy = packet[2] - ((f << 3) & 0x100);
    input_event(mouse_dev, EV_KEY, BTN_LEFT, f & 1);
    input_event(mouse_dev, EV_KEY, BTN_RIGHT, (f >> 1) & 1);
    input_event(mouse_dev, EV_KEY, BTN_MIDDLE, (f >> 2) & 1);
    input_event(mouse_dev, EV_REL, REL_X, dx);
    input_event(mouse_dev, EV_REL, REL_Y, -dy);      /* (PS/2: up is positive) */
    input_sync(mouse_dev);
}

static void kbd_irq(void)
{
    uint8_t st;
    while ((st = inb(CTRL)) & 1) {
        uint8_t b = inb(DATA);
        if (st & 0x20)                  /* from the mouse port */
            mouse_byte(b);
        else
            key(b);
    }
}

static int wait_write(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(CTRL) & 2))
            return 0;
    return -1;
}

static int wait_read(void)
{
    for (int i = 0; i < 100000; i++)
        if (inb(CTRL) & 1)
            return 0;
    return -1;
}

/* a byte from the mouse port within about n reads of the status (each
   ~1 us: 1000000 is about a second, what a reset may take); a keyboard
   byte meanwhile is passed on. -1: none came */
static int mouse_read(long n)
{
    for (long i = 0; i < n; i++) {
        uint8_t st = inb(CTRL);
        if (!(st & 1))
            continue;
        uint8_t b = inb(DATA);
        if (st & 0x20)
            return b;
        key(b);
    }
    return -1;
}

/* a byte to the mouse, and its acknowledgement (0xFA); 0xFE asks for it
   again (three times at most, as Linux's psmouse) */
static int mouse_cmd(uint8_t b)
{
    for (int tries = 0; tries < 3; tries++) {
        if (wait_write() < 0)
            return -1;
        outb(CTRL, 0xD4);
        if (wait_write() < 0)
            return -1;
        outb(DATA, b);
        int r = mouse_read(200000);
        if (r == 0xFA)
            return 0;
        if (r != 0xFE)
            return -1;
    }
    return -1;
}

/* the second port: on, its interrupt (IRQ 12) on, reset (0xFF: 0xFA, then
   0xAA and the id), defaults, reporting. The boot log says which, or why
   not (ticket 0041) */
static void mouse_init(void)
{
    wait_write();
    outb(CTRL, 0xA8);
    wait_write();
    outb(CTRL, 0x20);
    if (wait_read() < 0) {
        kprintf("rainyday: ps/2 mouse: none (the controller did not answer)\n");
        return;
    }
    uint8_t cfg = (uint8_t)((inb(DATA) | 0x02) & ~0x20);
    wait_write();
    outb(CTRL, 0x60);
    wait_write();
    outb(DATA, cfg);
    for (int i = 0; i < 64 && (inb(CTRL) & 1); i++)
        inb(DATA);                      /* (whatever was waiting) */
    int id = -1;
    if (mouse_cmd(0xFF) == 0) {
        int r = mouse_read(1000000);    /* 0xAA: its self-test passed */
        if (r != 0xAA) {
            kprintf("rainyday: ps/2 mouse: none (reset: %s %#x)\n", r < 0 ? "no answer" : "answered", r);
            return;
        }
        id = mouse_read(200000);
    }                                   /* (no acknowledgement of the reset: try without it) */
    if (mouse_cmd(0xF6) < 0 || mouse_cmd(0xF4) < 0) {
        kprintf("rainyday: ps/2 mouse: none (%s)\n", id < 0 ? "nothing on the second port" : "defaults or reporting refused");
        return;
    }
    if (id >= 0)
        kprintf("rainyday: ps/2 mouse: found (id %d)\n", id);
    else
        kprintf("rainyday: ps/2 mouse: found (no reset)\n");
    if (!(mouse_dev = input_new("PS/2 Generic Mouse", BUS_I8042, 2, 1)))
        return;
    input_set(mouse_dev, EV_KEY, BTN_LEFT);
    input_set(mouse_dev, EV_KEY, BTN_RIGHT);
    input_set(mouse_dev, EV_KEY, BTN_MIDDLE);
    input_set(mouse_dev, EV_REL, REL_X);
    input_set(mouse_dev, EV_REL, REL_Y);
    input_register(mouse_dev);
    irq_register(12, kbd_irq);
}

void kbd_init(void)
{
    if (inb(CTRL) == 0xFF)              /* no controller */
        return;
    for (int i = 0; i < 64 && (inb(CTRL) & 1); i++)
        inb(DATA);
    /* the configuration: port 1 interrupts and translation on, its clock running */
    if (wait_write() < 0)
        return;
    outb(CTRL, 0x20);
    if (wait_read() < 0)
        return;
    uint8_t cfg = inb(DATA);
    cfg = (uint8_t)((cfg | 0x01 | 0x40) & ~0x10);
    wait_write();
    outb(CTRL, 0x60);
    wait_write();
    outb(DATA, cfg);
    wait_write();
    outb(CTRL, 0xAE);                   /* port 1 on */
    wait_write();
    outb(DATA, 0xF4);                   /* the keyboard: scanning on */
    if (wait_read() == 0)
        inb(DATA);                      /* (its acknowledgement) */
    if ((kbd_dev = input_new("AT Translated Set 2 keyboard", BUS_I8042, 1, 1))) {
        for (int c = 1; c <= 0x58; c++)
            input_set(kbd_dev, EV_KEY, c);
        for (unsigned i = 0; i < sizeof e0_key; i++)
            if (e0_key[i])
                input_set(kbd_dev, EV_KEY, e0_key[i]);
        input_set(kbd_dev, EV_REP, 0);
        input_register(kbd_dev);
    }
    irq_register(1, kbd_irq);
    mouse_init();
}
