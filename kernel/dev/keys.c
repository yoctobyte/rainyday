/* Rainyday: the console's keyboard: every keyboard's keys (the PS/2 one's,
   virtio's, USB ones' through usbhid's uinput devices) type into the
   screen's console. The layout is US. Keys become the bytes a Linux console
   sends: DEL for backspace, ESC [ A for up, ESC [ 3 ~ for delete, and so on. */
#include <stdint.h>
#include "input.h"
#include "screen.h"
#include "../sysrq.h"
#include "../tty.h"

struct input_dev *scancode_kbd;

/* scan codes 0x00..0x39 */
static const char plain[] =
    "\0\033" "1234567890-=" "\177\t" "qwertyuiop[]" "\r\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char shifted[] =
    "\0\033" "!@#$%^&*()_+" "\177\t" "QWERTYUIOP{}" "\r\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";

static int shift, ctrl, alt, caps, numlock;

/* Linux key codes: set 1's scan codes are the codes, 0x01..0x58; the E0
   ones, 0x1C..0x5D, from this table (0: none) */
static const uint8_t e0_key[0x5E] = {
    [0x1C] = 96,  [0x1D] = 97,  [0x35] = 98,  [0x37] = 99,  [0x38] = 100, [0x47] = 102,
    [0x48] = 103, [0x49] = 104, [0x4B] = 105, [0x4D] = 106, [0x4F] = 107, [0x50] = 108,
    [0x51] = 109, [0x52] = 110, [0x53] = 111, [0x5B] = 125, [0x5C] = 126, [0x5D] = 127,
};

int key_from_e0(unsigned sc)
{
    return sc < sizeof e0_key ? e0_key[sc] : 0;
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

/* the grey keys' codes (KEY_HOME .. KEY_DELETE) as the keypad's: nav[] */
static const int8_t grey_nav[10] = { 0, 1, 2, 4, 6, 8, 9, 10, 11, 12 };

/* a key of any keyboard (the PS/2 one, a USB one through usbhid's uinput
   device, ...), as a Linux key code: into the console as Linux's does it.
   The modifiers are shared, as Linux's are. */
static void console_key(struct input_dev *d, int code, int value)
{
    int up = value == 0;
    if (sysrq_key(code, value))
        return;                         /* (Alt+SysRq+key: SysRq's, in any mode) */
    if (!screen_active() || tty_kbmode() == K_OFF)
        return;                         /* no screen (its console is elsewhere), or not wanted */
    if (tty_kbmode() == K_MEDIUMRAW) {  /* the key codes themselves */
        if (code < 0x80)
            tty_keyboard_input((char)(code | (up ? 0x80 : 0)));
        return;
    }
    if (tty_kbmode() == K_RAW) {        /* scan codes: the PS/2 keyboard's own (key()), others' made */
        if (d && d == scancode_kbd)
            return;
        if (code <= 0x58) {
            tty_keyboard_input((char)(code | (up ? 0x80 : 0)));
        } else {
            for (unsigned i = 0; i < sizeof e0_key; i++)
                if (e0_key[i] == code) {
                    tty_keyboard_input((char)0xE0);
                    tty_keyboard_input((char)(i | (up ? 0x80 : 0)));
                    break;
                }
        }
        return;
    }
    switch (code) {
    case 42: case 54:                   /* KEY_LEFTSHIFT, KEY_RIGHTSHIFT */
        shift = !up;
        return;
    case 29: case 97:                   /* KEY_LEFTCTRL, KEY_RIGHTCTRL */
        ctrl = !up;
        return;
    case 56: case 100:                  /* KEY_LEFTALT, KEY_RIGHTALT */
        alt = !up;
        return;
    case 58:                            /* KEY_CAPSLOCK */
        caps ^= value == 1;
        return;
    case 69:                            /* KEY_NUMLOCK */
        numlock ^= value == 1;
        return;
    }
    if (up)
        return;
    if (code == 96) {                   /* KEY_KPENTER */
        send("\r");
        return;
    }
    if (code == 98) {                   /* KEY_KPSLASH */
        send("/");
        return;
    }
    if (code == 103 && alt && !ctrl) {  /* Alt+Up: KeyboardSignal (KDSIGACCEPT) */
        tty_kbrequest();
        return;
    }
    if (code >= 102 && code <= 111) {   /* KEY_HOME .. KEY_DELETE */
        send(nav[grey_nav[code - 102]]);
        return;
    }
    if (code >= 0x47 && code <= 0x53) { /* the keypad */
        if (numlock) {
            char k[2] = {"789-456+1230."[code - 0x47], 0};
            send(k);
        } else {
            send(nav[code - 0x47]);
        }
        return;
    }
    if ((code >= 0x3B && code <= 0x44) || code == 0x57 || code == 0x58) {
        int n = code <= 0x44 ? code - 0x3B : code - 0x57 + 10;     /* F1..F12: 0..11 */
        if (alt)                        /* Alt+Fn (and Ctrl+Alt+Fn): console n + 1 */
            tty_switch(n + 1);
        else
            send(fkey[n]);
        return;
    }
    if (code >= (int)sizeof plain - 1)
        return;
    char c = (shift ? shifted : plain)[code];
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

void console_keys(void)
{
    input_console(console_key);
}
