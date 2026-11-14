/* Gibux x86-64: the PS/2 keyboard (the i8042 controller's first port),
   typing into the console. The controller translates to scan code set 1;
   the layout is US. Keys become the bytes a Linux console sends: DEL for
   backspace, ESC [ A for up, ESC [ 3 ~ for delete, and so on. */
#include <stdint.h>
#include "asm/io.h"
#include "irq.h"
#include "screen.h"
#include "../../tty.h"

#define DATA 0x60
#define CTRL 0x64                       /* read: status; write: a command */

/* scan codes 0x00..0x39 */
static const char plain[] =
    "\0\033" "1234567890-=" "\177\t" "qwertyuiop[]" "\r\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char shifted[] =
    "\0\033" "!@#$%^&*()_+" "\177\t" "QWERTYUIOP{}" "\r\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";

static int shift, ctrl, alt, caps, numlock, e0, skip;

static void send(const char *s)
{
    while (*s)
        tty_input(&console_tty, *s++);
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
    if (sc >= 0x3B && sc <= 0x44) {
        send(fkey[sc - 0x3B]);
        return;
    }
    if (sc == 0x57 || sc == 0x58) {
        send(fkey[sc - 0x57 + 10]);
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
        tty_input(&console_tty, '\033');
    tty_input(&console_tty, c);
}

static void kbd_irq(void)
{
    uint8_t st;
    while ((st = inb(CTRL)) & 1) {
        uint8_t b = inb(DATA);
        if (!(st & 0x20))               /* (0x20: from the mouse port) */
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
    irq_register(1, kbd_irq);
}
