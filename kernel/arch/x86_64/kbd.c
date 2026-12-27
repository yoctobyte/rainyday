/* Rainyday x86-64: the PS/2 keyboard and mouse (the i8042 controller's two
   ports). The controller translates to scan code set 1. Both are input
   devices (/dev/input/eventN): the keyboard's keys as Linux key codes,
   which the console takes from there (dev/keys.c), the mouse's motion and
   buttons. */
#include <stdint.h>
#include "asm/io.h"
#include "irq.h"
#include "../../dev/screen.h"
#include "../../tty.h"
#include "../../dev/input.h"
#include "../../kprintf.h"

#define DATA 0x60
#define CTRL 0x64                       /* read: status; write: a command */

static int e0, skip;
static struct input_dev *kbd_dev, *mouse_dev;

static void key_event(uint8_t sc, int ext, int up)
{
    int code = ext ? key_from_e0(sc) : (sc <= 0x58 ? sc : 0);
    if (!ext && sc == 0x54)
        code = 99;                      /* Alt+Print Screen's own code: KEY_SYSRQ (Linux's atkbd) */
    if (!code)
        return;
    input_event(kbd_dev, EV_KEY, code, !up);    /* (the console takes it from there: console_key) */
    input_sync(kbd_dev);
}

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

/* the EGA text screen's cursor (dev/screen.c) */
void screen_text_cursor(uint16_t pos)
{
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)pos);
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(pos >> 8));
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
   0xAA and the id), defaults, reporting. 0; -1: no mouse. The log says
   which, or why not (ticket 0041) */
static int mouse_setup(void)
{
    wait_write();
    outb(CTRL, 0xA8);
    wait_write();
    outb(CTRL, 0x20);
    if (wait_read() < 0) {
        kprintf("rainyday: ps/2 mouse: none (the controller did not answer)\n");
        return -1;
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
            return -1;
        }
        id = mouse_read(200000);
    }                                   /* (no acknowledgement of the reset: try without it) */
    if (mouse_cmd(0xF6) < 0 || mouse_cmd(0xF4) < 0) {
        kprintf("rainyday: ps/2 mouse: none (%s)\n", id < 0 ? "nothing on the second port" : "defaults or reporting refused");
        return -1;
    }
    if (id >= 0)
        kprintf("rainyday: ps/2 mouse: found (id %d)\n", id);
    else
        kprintf("rainyday: ps/2 mouse: found (no reset)\n");
    return 0;
}

static void mouse_init(void)
{
    if (mouse_setup() < 0 || !(mouse_dev = input_new("PS/2 Generic Mouse", BUS_I8042, 2, 1)))
        return;
    input_set(mouse_dev, EV_KEY, BTN_LEFT);
    input_set(mouse_dev, EV_KEY, BTN_RIGHT);
    input_set(mouse_dev, EV_KEY, BTN_MIDDLE);
    input_set(mouse_dev, EV_REL, REL_X);
    input_set(mouse_dev, EV_REL, REL_Y);
    input_register(mouse_dev);
    irq_register(12, kbd_irq);
}

/* the controller: port 1's interrupts and translation on, its clock
   running, the keyboard scanning; 0, or -1 when no controller answers */
static int ctrl_setup(void)
{
    if (inb(CTRL) == 0xFF)              /* no controller */
        return -1;
    for (int i = 0; i < 64 && (inb(CTRL) & 1); i++)
        inb(DATA);
    if (wait_write() < 0)
        return -1;
    outb(CTRL, 0x20);
    if (wait_read() < 0)
        return -1;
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
    return 0;
}

/* after S3: the controller was reset with the machine, and the mouse */
void kbd_resume(void)
{
    e0 = skip = got = 0;                /* (what was half received) */
    if (kbd_dev && ctrl_setup() == 0 && mouse_dev)
        mouse_setup();
}

void kbd_init(void)
{
    console_keys();                     /* (PS/2 or not) */
    if (ctrl_setup() < 0)
        return;
    if ((kbd_dev = input_new("AT Translated Set 2 keyboard", BUS_I8042, 1, 1))) {
        for (int c = 1; c <= 0x58; c++)
            input_set(kbd_dev, EV_KEY, c);
        for (unsigned i = 0; i < 0x5E; i++)
            if (key_from_e0(i))
                input_set(kbd_dev, EV_KEY, key_from_e0(i));
        scancode_kbd = kbd_dev;
        input_set(kbd_dev, EV_REP, 0);
        input_register(kbd_dev);
    }
    irq_register(1, kbd_irq);
    mouse_init();
}
