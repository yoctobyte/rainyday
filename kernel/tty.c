/* Rainyday: terminals. A small line discipline shared by the serial console
   and by pseudo-terminals: canonical mode (erase, kill, word erase, end of
   file) or raw, echo, CR/NL mapping, the signal keys for the foreground
   process group, and output processing (ONLCR). A pty pair is a master file
   (/dev/ptmx) whose writes are the slave's input and whose reads are the
   slave's output; the slave is /dev/pts/N. */
#include <stdint.h>
#include "asm/ioctls.h"
#include "asm/layout.h"
#ifdef ARCH_OWN_ABI
#include "asm/abi.h"
#endif
#ifndef ARCH_TERMIOS_PAD
#define ARCH_TERMIOS_PAD 0               /* struct termios's characters past the 19 there are */
#endif
#include "tty.h"
#include "fs.h"
#include "proc.h"
#include "ns.h"
#include "cred.h"
#include "errno.h"
#include "uaccess.h"
#include "console.h"
#include "kmalloc.h"
#include "kprintf.h"
#include "lib/string.h"
#include "nospec.h"

#define TIOCMGET  0x5415
#define TIOCMBIS  0x5416
#define TIOCMBIC  0x5417
#define TIOCMSET  0x5418
#define TIOCM_DTR 0x002
#define TIOCM_RTS 0x004
#ifdef ARCH_TIOCM_OWN                   /* (MIPS's) */
#define TIOCM_CTS 0x040
#define TIOCM_CAR 0x100
#define TIOCM_RNG 0x200
#define TIOCM_DSR 0x400
#else
#define TIOCM_CTS 0x020
#define TIOCM_CAR 0x040
#define TIOCM_RNG 0x080
#define TIOCM_DSR 0x100
#endif
#define TIOCPKT_IOCTL 64
#define TTYHOST_ALIAS 0x54E0            /* (Rainyday's: the name for a tty-host's tty, in /dev) */
#ifndef POLLPRI
#define POLLPRI 0x002
#endif

#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define VSUSP 10
#define VWERASE 14

#define IGNCR  0000200
#define ICRNL  0000400
#define INLCR  0000100
#define OPOST  0000001
#define ONLCR  0000004
#define ISIG   0000001
#define ICANON 0000002
#define ECHO   0000010
#define ECHOE  0000020
#define ECHOK  0000040
#define ECHONL 0000100
#define ECHOCTL 0001000
#define ECHOKE 0004000
#define IEXTEN 0100000

#define CBAUD      0010017
#define CBAUDEX    0010000
#define BOTHER     0010000
#define CIBAUD     (CBAUD << 16)
#define KDSETMODE  0x4B3A
#define KDGETMODE  0x4B3B
#define KDGKBTYPE     0x4B33
#define VT_OPENQRY    0x5600
#define VT_GETMODE    0x5601
#define VT_SETMODE    0x5602
#define VT_GETSTATE   0x5603
#define VT_RELDISP    0x5605
#define VT_ACTIVATE   0x5606
#define VT_WAITACTIVE 0x5607
#define VT_DISALLOCATE 0x5608
#define KDGKBMODE  0x4B44
#define KDSKBMODE  0x4B45
#define KDGKBENT   0x4B46
#define KDGKBSENT  0x4B48
#define KDSIGACCEPT 0x4B4E

/* ---- the console's keymap, as Linux's KDGKBENT tells it (ticket 0049) ----
   A US layout in Linux's encoding (<linux/keyboard.h>: K(type, value);
   key codes as <linux/input-event-codes.h>), written from those, for the
   programs that build their own map from it (X's kdrive: without it no
   letter reached a client). Tables: 0 plain, 1 shift, 2 AltGr, 4 ctrl,
   5 shift+ctrl, 8 alt, 12 ctrl+alt; the others have no map. */
#define KT_LATIN 0
#define KT_FN    1
#define KT_SPEC  2
#define KT_PAD   3
#define KT_CONS  5
#define KT_CUR   6
#define KT_SHIFT 7
#define KT_META  8
#define KT_LETTER 11
#define KV(t, v)    ((uint16_t)((t) << 8 | (v)))
#define K_HOLE      KV(KT_SPEC, 0)
#define K_NOSUCHMAP KV(KT_SPEC, 127)

/* key codes 1..57 and 86: the characters, plain and shifted (0: none) */
static const char km_plain[] =
    "\0\033" "1234567890-=" "\177\t" "qwertyuiop[]" "\r\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char km_shift[] =
    "\0\033" "!@#$%^&*()_+" "\177\t" "QWERTYUIOP{}" "\r\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";

/* the keys that are no character: the same in every table */
static uint16_t km_key(int code)
{
    static const uint16_t pad[] = {     /* key codes 71..83: 7 8 9 - 4 5 6 + 1 2 3 0 . */
        KV(KT_PAD, 7), KV(KT_PAD, 8), KV(KT_PAD, 9), KV(KT_PAD, 11), KV(KT_PAD, 4), KV(KT_PAD, 5),
        KV(KT_PAD, 6), KV(KT_PAD, 10), KV(KT_PAD, 1), KV(KT_PAD, 2), KV(KT_PAD, 3), KV(KT_PAD, 0),
        KV(KT_PAD, 16),
    };
    switch (code) {
    case 28:  return KV(KT_SPEC, 1);            /* Enter: K_ENTER */
    case 29: case 97: return KV(KT_SHIFT, 2);   /* Ctrl: KG_CTRL */
    case 42: case 54: return KV(KT_SHIFT, 0);   /* Shift */
    case 56:  return KV(KT_SHIFT, 3);           /* Alt */
    case 100: return KV(KT_SHIFT, 1);           /* AltGr */
    case 55:  return KV(KT_PAD, 12);            /* keypad * */
    case 58:  return KV(KT_SPEC, 7);            /* Caps Lock */
    case 69:  return KV(KT_SPEC, 8);            /* Num Lock */
    case 70:  return KV(KT_SPEC, 9);            /* Scroll Lock: K_HOLD */
    case 87:  return KV(KT_FN, 10);             /* F11 */
    case 88:  return KV(KT_FN, 11);             /* F12 */
    case 96:  return KV(KT_PAD, 14);            /* keypad Enter */
    case 98:  return KV(KT_PAD, 13);            /* keypad / */
    case 102: return KV(KT_FN, 20);             /* Home: K_FIND */
    case 103: return KV(KT_CUR, 3);             /* Up */
    case 104: return KV(KT_FN, 24);             /* Page Up */
    case 105: return KV(KT_CUR, 1);             /* Left */
    case 106: return KV(KT_CUR, 2);             /* Right */
    case 107: return KV(KT_FN, 23);             /* End: K_SELECT */
    case 108: return KV(KT_CUR, 0);             /* Down */
    case 109: return KV(KT_FN, 25);             /* Page Down */
    case 110: return KV(KT_FN, 21);             /* Insert */
    case 111: return KV(KT_FN, 22);             /* Delete: K_REMOVE */
    }
    if (code >= 59 && code <= 68)
        return KV(KT_FN, code - 59);            /* F1..F10 */
    if (code >= 71 && code <= 83)
        return pad[code - 71];
    return K_HOLE;
}

static uint16_t keymap_entry(int table, int code)
{
    if (table != 0 && table != 1 && table != 2 && table != 4 && table != 5 && table != 8 && table != 12)
        return code ? K_HOLE : K_NOSUCHMAP;
    int shifted = table & 1, ctrl = table & 4, alt = table & 8;
    char c = 0;
    if (code < 58)
        c = shifted ? km_shift[code] : km_plain[code];
    else if (code == 86)
        c = shifted ? '>' : '<';                /* (the key left of Z on a 102-key board) */
    if (code == 28 || code == 15 || code == 14 || code == 1)
        c = 0;                                  /* (Enter, Tab, Backspace, Esc: below) */
    if (!c) {
        if (code == 1)
            return KV(alt ? KT_META : KT_LATIN, 033);
        if (code == 14)
            return KV(alt ? KT_META : KT_LATIN, 0177);
        if (code == 15)
            return KV(alt ? KT_META : KT_LATIN, '\t');
        if (table == 12 && code >= 59 && code <= 68)
            return KV(KT_CONS, code - 59);      /* Ctrl+Alt+Fn: that console */
        if (table == 8 && code == 103)
            return KV(KT_SPEC, 11);             /* Alt+Up: K_SPAWNCONSOLE (KDSIGACCEPT's) */
        return km_key(code);
    }
    if (table == 2)
        return K_HOLE;                          /* (US: nothing on AltGr) */
    if (ctrl) {
        char u = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
        if (u >= '@' && u <= '_')
            c = (char)(u - '@');                /* ^A.. ^_ ; ^[ ^\ ^] */
        else if (c == ' ' || c == '2' || c == '@')
            c = 0;                              /* ^@ */
        else if (c == '6' || c == '^')
            c = 036;
        else if (c == '-' || c == '_')
            c = 037;
        else if (c == '/' || c == '?')
            c = 0177;
        else
            return K_HOLE;
        return KV(alt ? KT_META : KT_LATIN, (uint8_t)c);
    }
    if (alt)
        return KV(KT_META, (uint8_t)c);
    return KV(c >= 'a' && c <= 'z' ? KT_LETTER : c >= 'A' && c <= 'Z' ? KT_LETTER : KT_LATIN, (uint8_t)c);
}

/* the strings the function keys send (KT_FN values), as Linux's default */
static const char *keymap_string(int fn)
{
    static const char *const s[26] = {
        "\033[[A", "\033[[B", "\033[[C", "\033[[D", "\033[[E", "\033[17~", "\033[18~", "\033[19~",
        "\033[20~", "\033[21~", "\033[23~", "\033[24~", "\033[25~", "\033[26~", "\033[28~", "\033[29~",
        "\033[31~", "\033[32~", "\033[33~", "\033[34~", "\033[1~", "\033[2~", "\033[3~", "\033[4~",
        "\033[5~", "\033[6~",
    };
    return fn < 26 ? s[fn] : "";
}


static const struct ktermios default_tio = {
    .c_iflag = ICRNL | 0002000,                 /* ICRNL IXON */
    .c_oflag = OPOST | ONLCR,
    .c_cflag = 0000277,                         /* B38400 CS8 CREAD */
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN,
    .c_cc = { 3, 034, 0177, 025, 4, 0, 1, 0, 021, 023, 032, 0, 022, 017, 027, 026, 0 },
};

struct tty console_tty;                 /* console 1 */
static struct tty *cons[NCONS + 1] = { 0, &console_tty };
static struct tty *ptys[NPTY];

/* the console each endpoint is on: the screen and ttyS0 on console 1 */
static int ep_cons[NEP] = { 1, 1 };

static void console_out(struct tty *t, char c)
{
    tty_cons_putc(t->cons, c);
}

static void cons_setup(struct tty *t, int n)
{
    memset(t, 0, sizeof *t);
    t->tio = default_tio;
    t->winsize[0] = 24;
    t->winsize[1] = 80;
    screen_winsize(t->winsize);         /* (the screen's, when there is one) */
    t->index = -1;
    t->out = console_out;
    t->rdev = DEV(4, n);
    t->cons = n;
    t->kbmode = K_UNICODE;
}

void tty_init(void)
{
    cons_setup(&console_tty, 1);
}

struct tty *tty_cons(int n, int create)
{
    if (n < 1 || n > NCONS)
        return 0;
    if (!cons[n] && create) {
        struct tty *t = kmalloc(sizeof *t);
        if (!t)
            return 0;
        cons_setup(t, n);
        cons[n] = t;
    }
    return cons[n];
}

int tty_ep_console(int ep)
{
    return ep >= 0 && ep < NEP ? ep_cons[ep] : 0;
}

int tty_attach(int ep, int n)
{
    if (ep < 0 || ep >= NEP || n < 0 || n > NCONS)
        return -EINVAL;
    if (ep != EP_SCREEN && !console_serial_present(ep - 1))
        return -ENODEV;
    if (n && !tty_cons(n, 1))
        return -ENOMEM;
    if (ep == EP_SCREEN)
        return n ? tty_switch(n) : -EINVAL;
    ep_cons[ep] = n;
    changed(&vt_changes);            /* (/sys/class/tty/tty0/active) */
    return 0;
}

/* raw output on console n: on each serial port attached to it, and into
   its text on the screen (shown when the screen is on it) */
void tty_cons_putc(int n, char c)
{
    for (int k = 0; k < NSERIAL; k++)
        if (ep_cons[1 + k] == n && console_serial_present(k))
            console_serial_putc(k, c);
    screen_vt_putc(n, c);
}

void tty_keyboard_input(char c)
{
    struct tty *t = tty_cons(ep_cons[EP_SCREEN], 0);
    if (t)
        tty_input(t, c);
}

void tty_serial_input(int k, char c)
{
    struct tty *t = k >= 0 && k < NSERIAL ? tty_cons(ep_cons[1 + k], 0) : 0;
    if (t)
        tty_input(t, c);
}

void tty_screen_reply(int n, char c)
{
    if (ep_cons[EP_SCREEN] == n && cons[n])     /* (the screen answers only what it shows) */
        tty_input(cons[n], c);
}

int tty_kbmode(void)
{
    struct tty *t = tty_cons(ep_cons[EP_SCREEN], 0);
    return t ? t->kbmode : K_UNICODE;
}

/* ---- virtual terminals: the screen moved between consoles ---- */

#define VT_AUTO    0
#define VT_PROCESS 1
#define VT_ACKACQ  2

static int vt_owner_alive(struct tty *t)
{
    return t->vt.mode == VT_PROCESS && t->vt_pid && proc_find(t->vt_pid);
}

static int vt_complete(int n)
{
    struct tty *t = tty_cons(n, 1);
    if (!t)
        return -ENOMEM;
    ep_cons[EP_SCREEN] = n;
    changed(&vt_changes);            /* (/sys/class/tty/tty0/active) */
    screen_show(n);
    wakeup(&ep_cons[EP_SCREEN]);        /* (VT_WAITACTIVE) */
    if (vt_owner_alive(t) && t->vt.acqsig)
        signal_send_process(proc_find(t->vt_pid), t->vt.acqsig);
    return 0;
}

/* a process went: a console it held (VT_PROCESS) is free again, and a
   switch that waited for its answer happens; its pid may come back as
   another process, which must not get the signals */
void tty_proc_exit(int tgid)
{
    for (int n = 1; n <= NCONS; n++) {
        struct tty *t = cons[n];
        if (!t || !t->vt_pid || t->vt_pid != tgid)
            continue;
        memset(&t->vt, 0, sizeof t->vt);
        t->vt_pid = 0;
        if (t->vt_pending) {
            int k = t->vt_pending;
            t->vt_pending = 0;
            vt_complete(k);
        }
    }
}

/* the screen to console n: at once, unless a display server holds the one
   shown (VT_PROCESS): it is asked to let go (its release signal), and the
   switch happens when it says so (VT_RELDISP 1) */
int tty_switch(int n)
{
    if (n < 1 || n > NCONS || !console_screen_present())
        return -ENXIO;
    int cur = ep_cons[EP_SCREEN];
    if (n == cur)
        return 0;
    struct tty *c = tty_cons(cur, 0);
    if (c && vt_owner_alive(c) && c->vt.relsig) {
        if (!tty_cons(n, 1))
            return -ENOMEM;
        c->vt_pending = n;
        signal_send_process(proc_find(c->vt_pid), c->vt.relsig);
        return 0;
    }
    return vt_complete(n);
}

/* rainyday.console=screen:1,ttyS0:1,ttyS1:2 (the rest as they are) */
int console_param(const char *s)
{
    while (*s) {
        int ep;
        if (memcmp(s, "screen:", 7) == 0) {
            ep = EP_SCREEN;
            s += 7;
        } else if (memcmp(s, "ttyS", 4) == 0 && s[4] >= '0' && s[4] < '0' + NSERIAL && s[5] == ':') {
            ep = 1 + (s[4] - '0');
            s += 6;
        } else {
            return -1;
        }
        int n = 0;
        while (*s >= '0' && *s <= '9')
            n = n * 10 + (*s++ - '0');
        if (n > NCONS || (*s && *s != ','))
            return -1;
        ep_cons[ep] = n;                /* (consoles are made as they are used) */
        changed(&vt_changes);            /* (/sys/class/tty/tty0/active) */
        if (*s == ',')
            s++;
    }
    return 0;
}

static void ring_put(struct tty *t, uint16_t c)
{
    if (t->rtail - t->rhead < TTY_RING)
        t->ring[t->rtail++ % TTY_RING] = c;
}

static void out(struct tty *t, char c)
{
    if ((t->tio.c_oflag & OPOST) && (t->tio.c_oflag & ONLCR) && c == '\n')
        t->out(t, '\r');
    t->out(t, c);
}

static void echo_char(struct tty *t, char c)
{
    if (!(t->tio.c_lflag & ECHO))
        return;
    unsigned char u = (unsigned char)c;
    if ((t->tio.c_lflag & ECHOCTL) && (u < 32 || u == 127) && c != '\n' && c != '\t') {
        out(t, '^');
        out(t, u == 127 ? '?' : (char)(u + 64));
    } else {
        out(t, c);
    }
}

static void erase_one(struct tty *t)
{
    if (!t->elen)
        return;
    unsigned char u = (unsigned char)t->edit[--t->elen];
    if (t->tio.c_lflag & ECHO) {
        int w = (u < 32 || u == 127) && (t->tio.c_lflag & ECHOCTL) ? 2 : 1;
        while (w--) {
            out(t, '\b');
            out(t, ' ');
            out(t, '\b');
        }
    }
}

static void line_done(struct tty *t, int eof)
{
    for (int i = 0; i < t->elen; i++)
        ring_put(t, (unsigned char)t->edit[i]);
    if (eof)
        ring_put(t, TTY_EOF);
    t->elen = 0;
    t->lines++;
}

static void wake_tty(struct tty *t)
{
    wakeup(t);
    if (t->polled) {                    /* (pollers: only if one looked, as a pipe) */
        t->polled = 0;
        wakeup(&poll_chan);
    }
}

void tty_input(struct tty *t, char c)
{
    unsigned char u = (unsigned char)c;
    struct ktermios *tio = &t->tio;
    if (u == '\r' && (tio->c_iflag & IGNCR))
        return;
    if (u == '\r' && (tio->c_iflag & ICRNL))
        c = '\n', u = '\n';
    else if (u == '\n' && (tio->c_iflag & INLCR))
        c = '\r', u = '\r';

    if (tio->c_lflag & ISIG) {
        int sig = 0;
        if (u == tio->c_cc[VINTR])
            sig = SIGINT;
        else if (u == tio->c_cc[VQUIT])
            sig = SIGQUIT;
        else if (u == tio->c_cc[VSUSP])
            sig = SIGTSTP;
        if (sig && u) {
            echo_char(t, c);
            t->elen = 0;
            t->rhead = t->rtail;
            t->lines = 0;
            signal_send_group(t->fg_pgrp, sig);
            wake_tty(t);
            return;
        }
    }

    if (tio->c_lflag & ICANON) {
        if (u == tio->c_cc[VERASE] || u == '\b') {
            erase_one(t);
            return;
        }
        if (u == tio->c_cc[VWERASE] && (tio->c_lflag & IEXTEN)) {
            while (t->elen && t->edit[t->elen - 1] == ' ')
                erase_one(t);
            while (t->elen && t->edit[t->elen - 1] != ' ')
                erase_one(t);
            return;
        }
        if (u == tio->c_cc[VKILL]) {
            while (t->elen)
                erase_one(t);
            return;
        }
        if (u == tio->c_cc[VEOF]) {
            line_done(t, 1);
            wake_tty(t);
            return;
        }
        if (u == '\n') {
            if (t->elen < (int)sizeof t->edit)
                t->edit[t->elen++] = c;
            if ((tio->c_lflag & ECHO) || (tio->c_lflag & ECHONL))
                out(t, '\n');
            line_done(t, 0);
            wake_tty(t);
            return;
        }
        if (t->elen < (int)sizeof t->edit - 1) {
            t->edit[t->elen++] = c;
            echo_char(t, c);
        }
        return;
    }

    ring_put(t, u);
    echo_char(t, c);
    wake_tty(t);
}

static int ready(struct tty *t)
{
    if (t->tio.c_lflag & ICANON)
        return t->lines > 0;
    return t->rtail != t->rhead;
}

static int hung_up(struct tty *t)
{
    return t->index >= 0 && t->master_closed;
}

static void pty_slave_out(struct tty *t, char c);

int tty_poll(struct tty *t)
{
    t->polled = 1;
    if (hung_up(t))
        return POLLIN | POLLHUP | POLLOUT;
    int room = t->out != pty_slave_out || !t->master_open ||
               TTY_RING - (t->mtail - t->mhead) >= 2;
    return (ready(t) ? POLLIN : 0) | (room ? POLLOUT : 0);
}

long tty_read(struct tty *t, char *buf, uint64_t n, int nonblock)
{
    if (n == 0)
        return 0;
    /* a background job reading its terminal stops (SIGTTIN) */
    struct proc *p = current;
    if (p && p->ctty == t && t->fg_pgrp && p->pgid != t->fg_pgrp) {
        if (!signal_wanted(p, SIGTTIN))
            return -EIO;
        signal_send_group(p->pgid, SIGTTIN);
        return -EINTR;
    }
    while (!ready(t)) {
        if (hung_up(t))
            return 0;
        if (!(t->tio.c_lflag & ICANON) && t->tio.c_cc[VMIN] == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(t) < 0)
            return -EINTR;
    }
    uint64_t done = 0;
    if (t->tio.c_lflag & ICANON) {
        while (done < n && t->rhead != t->rtail) {
            uint16_t c = t->ring[t->rhead % TTY_RING];
            if (c == TTY_EOF) {
                if (done == 0) {        /* the ^D on its own: end of file */
                    t->rhead++;
                    t->lines--;
                }
                break;                  /* else stop before it: next read gets it */
            }
            t->rhead++;
            buf[done++] = (char)c;
            if (c == '\n') {
                t->lines--;
                break;
            }
        }
        /* a ^D after text ends that line too */
        if (done && t->rhead != t->rtail && t->ring[t->rhead % TTY_RING] == TTY_EOF &&
            buf[done - 1] != '\n') {
            t->rhead++;
            t->lines--;
        }
    } else {
        while (done < n && t->rhead != t->rtail) {
            uint16_t c = t->ring[t->rhead++ % TTY_RING];
            if (c != TTY_EOF)
                buf[done++] = (char)c;
        }
    }
    return (long)done;
}

long tty_write(struct tty *t, const char *buf, uint64_t n, int nonblock)
{
    if (hung_up(t))
        return -EIO;
    for (uint64_t i = 0; i < n; i++) {
        /* a pty's writer waits for room in the master's ring, as Linux's;
           O_NONBLOCK or a signal: a short count, or EAGAIN/EINTR if none went (ticket 0136).
           Echo is not held: it is dropped when the ring is full. */
        while (t->out == pty_slave_out && t->master_open) {
            uint64_t need = buf[i] == '\n' && (t->tio.c_oflag & OPOST) &&
                            (t->tio.c_oflag & ONLCR) ? 2 : 1;
            if (TTY_RING - (t->mtail - t->mhead) >= need)
                break;
            if (nonblock)
                return i ? (long)i : -EAGAIN;
            if (sleep_on(t) < 0)
                return i ? (long)i : -EINTR;
            if (hung_up(t))
                return -EIO;
        }
        out(t, buf[i]);
    }
    return (long)n;
}

/* ---- pseudo-terminals ---- */

static void pty_slave_out(struct tty *t, char c)
{
    if (t->mtail - t->mhead < TTY_RING)
        t->mring[t->mtail++ % TTY_RING] = c;
    wake_tty(t);
}

struct tty *pty_open_master(void)
{
    for (int i = 0; i < NPTY; i++) {
        if (ptys[i])
            continue;
        struct tty *t = kzalloc(sizeof *t);
        if (!t)
            return 0;
        t->tio = default_tio;
        t->winsize[0] = 24;
        t->winsize[1] = 80;
        t->index = i;
        t->out = pty_slave_out;
        t->rdev = DEV(136, i);
        t->locked = 1;
        t->master_open = 1;
        ptys[i] = t;
        char path[32];
        ksnprintf(path, sizeof path, "%d", i);
        cred_kernel(1);
        struct inode *node;
        if (fs_mknod(fs_ipath(mount_ptsroot()), path, S_IFCHR | 0620, t->rdev) == 0 &&
            fs_lookup(fs_ipath(mount_ptsroot()), path, &node) == 0 && current) {
            node->uid = current->fsuid; /* the opener of /dev/ptmx owns the pty, */
            node->gid = 5;              /* group tty, 0620: as Linux's devpts (gid=5,mode=620) */
        }
        cred_kernel(0);
        return t;
    }
    return 0;
}

struct tty *pty_slave(int index)
{
    if (index < 0 || index >= NPTY)
        return 0;
    index = (int)array_index_nospec(index, NPTY);  /* (0163: Spectre v1, /dev/pts/N's N) */
    if (!ptys[index] || ptys[index]->master_closed || ptys[index]->locked)
        return 0;
    return ptys[index];
}

/* /dev/tty-host (ticket 0089): a pty whose master a userland driver
   serves as a device's tty (a USB modem: CDC-ACM). Packet mode from the
   start; the slave's termios and modem-line changes come to the master as
   TIOCPKT_IOCTL (it reads them with TCGETS2 and TIOCMGET); the slave stays
   for the next opener when one closes it. Only for CAP_SYS_ADMIN at open:
   the master may then name the tty in /dev (TTYHOST_ALIAS). */
struct tty *tty_host_new(void)
{
    struct tty *t = pty_open_master();
    if (!t)
        return 0;
    t->host = 1;
    t->packet = 1;
    t->locked = 0;
    return t;
}

struct tty *tty_host_open(int *err)
{
    if (!capable(CAP_SYS_ADMIN)) {
        *err = -EPERM;
        return 0;
    }
    struct tty *t = tty_host_new();
    if (!t)
        *err = -ENOSPC;
    return t;
}

struct tty *tty_alias(uint32_t rdev)
{
    for (int i = 0; i < NPTY; i++)
        if (ptys[i] && ptys[i]->alias_rdev == rdev && !ptys[i]->master_closed)
            return ptys[i];
    return 0;
}

/* the slave changed what the driver must pass on to the device */
static void host_notify(struct tty *t)
{
    if (t->host && t->packet) {
        t->pktctl |= TIOCPKT_IOCTL;
        wake_tty(t);
    }
}

/* ---- the kernel log on a USB serial port (rainyday.logtty=, ticket 0147) ----
   When the tty-host tty of that name appears (usbhid's ttyACMn/ttyUSBn),
   the log goes to it from the oldest line kept (the boot's, if the ring
   still holds them), then each new line. Never waits on the driver: the
   port's output ring is topped up from the log as the driver reads it;
   what the log ring overwrote meanwhile is skipped, and said. A replug
   goes on where the last one stopped. Lines as the log keeps them, without
   their "<p>", each ended by CR LF. */
static char logtty_want[16];
static struct tty *logtty;
static uint64_t logtty_pos, logtty_lost, logtty_said;
static int logtty_bol = 1, logtty_skip, logtty_busy;

int logtty_param(const char *s)
{
    size_t n = strlen(s);
    if (n < 7 || n >= sizeof logtty_want || (memcmp(s, "ttyACM", 6) != 0 && memcmp(s, "ttyUSB", 6) != 0))
        return -1;
    for (size_t i = 6; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return -1;
    memcpy(logtty_want, s, n + 1);
    return 0;
}

static void logtty_put(struct tty *t, char c)
{
    t->mring[t->mtail++ % TTY_RING] = c;
}

static void logtty_fill(void)
{
    struct tty *t = logtty;
    if (!t || logtty_busy)
        return;
    logtty_busy = 1;                    /* (nothing here prints; a guard all the same) */
    uint64_t was = t->mtail;
    for (;;) {
        uint64_t room = TTY_RING - (t->mtail - t->mhead);
        if (logtty_lost > logtty_said) {
            char m[64];
            int k = ksnprintf(m, sizeof m, "\r\n[logtty: %llu bytes of the log lost]\r\n",
                              (unsigned long long)(logtty_lost - logtty_said));
            if (room < (uint64_t)k)
                break;
            for (int i = 0; i < k; i++)
                logtty_put(t, m[i]);
            logtty_said = logtty_lost;
            logtty_bol = 1;             /* (the next whole line's "<p>" goes) */
            continue;
        }
        if (room < 2)
            break;
        char b[128];
        size_t want = room / 2 < sizeof b ? (size_t)(room / 2) : sizeof b;   /* (each byte at most 2: LF as CR LF) */
        size_t n = klog_raw(&logtty_pos, b, want, &logtty_lost);
        if (!n)
            break;
        for (size_t i = 0; i < n; i++) {
            char c = b[i];
            if (logtty_bol && c == '<')
                logtty_skip = 1;
            logtty_bol = c == '\n';
            if (logtty_skip) {
                if (c == '>')
                    logtty_skip = 0;
                continue;
            }
            if (c == '\n')
                logtty_put(t, '\r');
            logtty_put(t, c);
        }
    }
    if (t->mtail != was)
        wake_tty(t);
    logtty_busy = 0;
}

void logtty_kick(void)
{
    if (logtty)
        logtty_fill();
}

/* TTYHOST_ALIAS: the name prefix ("ttyACM": major 166, "ttyUSB": 188),
   the lowest number free; that number, or an error */
static long host_alias(struct tty *t, unsigned long arg)
{
    char want[16];
    if (!t->host || t->alias_rdev)
        return t->host ? -EBUSY : -ENOTTY;
    if (copy_from_user(want, arg, sizeof want))
        return -EFAULT;
    want[15] = 0;
    uint32_t major = !strcmp(want, "ttyACM") ? 166 : !strcmp(want, "ttyUSB") ? 188 : 0;
    if (!major)
        return -EINVAL;
    for (uint32_t n = 0; n < 256; n++) {
        if (tty_alias(DEV(major, n)))
            continue;
        char name[16];
        ksnprintf(name, sizeof name, "%s%u", want, n);
        cred_kernel(1);
        struct inode *node;
        int r = fs_mknod(fs_ipath(mount_devroot()), name, S_IFCHR | 0660, DEV(major, n));
        if (r == 0 && fs_lookup(fs_ipath(mount_devroot()), name, &node) == 0)
            node->gid = 20;             /* group dialout, as udev's rules make it */
        cred_kernel(0);
        if (r < 0 && r != -EEXIST)
            return r;
        memcpy(t->alias, name, sizeof name);
        t->alias_rdev = DEV(major, n);
        if (logtty_want[0] && !logtty && strcmp(name, logtty_want) == 0) {
            logtty = t;
            logtty_fill();
        }
        return (long)n;
    }
    return -ENOSPC;
}

static void pty_maybe_free(struct tty *t)
{
    if (!t->master_closed || t->slave_refs > 0)
        return;
    char path[32];
    ksnprintf(path, sizeof path, "%d", t->index);
    cred_kernel(1);
    fs_unlink(fs_ipath(mount_ptsroot()), path);
    cred_kernel(0);
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].ctty == t)
            procs[i].ctty = 0;
    ptys[t->index] = 0;
    kfree(t);
}

void pty_close_master(struct tty *t)
{
    t->master_closed = 1;
    if (t == logtty)
        logtty = 0;                     /* (unplugged: the place in the log is kept) */
    if (t->alias_rdev) {                /* (a device's name goes with it: new opens fail) */
        cred_kernel(1);
        fs_unlink(fs_ipath(mount_devroot()), t->alias);
        cred_kernel(0);
        t->alias_rdev = 0;
    }
    if (t->sid)
        signal_send_group(t->fg_pgrp, SIGHUP);
    wake_tty(t);
    pty_maybe_free(t);
}

void tty_slave_ref(struct tty *t, int delta)
{
    if (t->index < 0) {
        t->opens += delta;
        /* the last file on a console closed (a display server ended, or
           died): text again, the keyboard typing, no one holding it */
        if (t->cons && !t->opens) {
            t->graphics = 0;
            screen_set_graphics(t->cons, 0);
            t->kbmode = K_UNICODE;
            memset(&t->vt, 0, sizeof t->vt);
            t->vt_pid = 0;
            if (t->vt_pending) {
                int n = t->vt_pending;
                t->vt_pending = 0;
                vt_complete(n);
            }
        }
        return;
    }
    t->slave_refs += delta;
    if (delta < 0)
        pty_maybe_free(t);
}

long pty_master_read(struct tty *t, char *buf, uint64_t n, int nonblock)
{
    while (t->mhead == t->mtail && !(t->packet && t->pktctl)) {
        if (t->slave_ever && t->slave_refs == 0 && !t->host)
            return -EIO;                /* no slave left: like Linux (a device's stays for the next opener) */
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(t) < 0)
            return -EINTR;
    }
    if (n == 0)
        return 0;
    uint64_t done = 0;
    if (t->packet) {                    /* the status byte: control bits alone, or 0 and data */
        buf[done++] = (char)t->pktctl;
        if (t->pktctl) {
            t->pktctl = 0;
            return 1;
        }
    }
    while (done < n && t->mhead != t->mtail)
        buf[done++] = t->mring[t->mhead++ % TTY_RING];
    if (t == logtty)
        logtty_fill();
    wake_tty(t);                        /* (writers waiting for room) */
    return (long)done;
}

long pty_master_write(struct tty *t, const char *buf, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
        tty_input(t, buf[i]);
    return (long)n;
}

int pty_master_poll(struct tty *t)
{
    int ev = POLLOUT;
    t->polled = 1;
    if (t->mhead != t->mtail)
        ev |= POLLIN;
    if (t->packet && t->pktctl)
        ev |= POLLIN | POLLPRI;
    if (t->slave_ever && t->slave_refs == 0 && !t->host)
        ev |= POLLHUP;
    return ev;
}

/* ---- ioctls ---- */

/* a speed code of c_cflag (B0..B4000000) in bits per second */
static uint32_t baud(uint32_t code)
{
    static const uint32_t low[16] = {0, 50, 75, 110, 134, 150, 200, 300, 600, 1200,
                                     1800, 2400, 4800, 9600, 19200, 38400};
    static const uint32_t high[15] = {0, 57600, 115200, 230400, 460800, 500000, 576000,
                                      921600, 1000000, 1152000, 1500000, 2000000,
                                      2500000, 3000000, 3500000};
    if (!(code & CBAUDEX))
        return low[code & 15];
    code &= 15;
    return code == 15 ? 4000000 : high[code];
}

/* TCSETS and TCSETS2 (with the speeds when the code is BOTHER) */
static long set_termios(struct tty *t, uint64_t req, unsigned long arg, int two)
{
    struct { struct ktermios tio; uint8_t pad[ARCH_TERMIOS_PAD]; uint32_t ispeed, ospeed; } in;    /* (termios2: the speeds after) */
    if (copy_from_user(&in, arg, two ? sizeof in : sizeof in.tio + ARCH_TERMIOS_PAD))
        return -EFAULT;
#ifdef ARCH_OWN_ABI
    arch_termios_in(&in.tio);
#endif
    int was_canon = t->tio.c_lflag & ICANON;
    t->tio = in.tio;
    if (two && (t->tio.c_cflag & CBAUD) == BOTHER) {
        t->ispeed = in.ispeed;
        t->ospeed = in.ospeed;
    }
    if (req == TCSETSF || req == TCSETSF2) {
        t->rhead = t->rtail;
        t->lines = 0;
        t->elen = 0;
    } else if (was_canon && !(t->tio.c_lflag & ICANON)) {
        /* leaving canonical mode: what was typed becomes readable */
        for (int i = 0; i < t->elen; i++)
            ring_put(t, (unsigned char)t->edit[i]);
        t->elen = 0;
        t->lines = 0;
    } else if (!was_canon && (t->tio.c_lflag & ICANON)) {
        t->lines = 0;
        for (uint64_t i = t->rhead; i < t->rtail; i++)
            if (t->ring[i % TTY_RING] == '\n' || t->ring[i % TTY_RING] == TTY_EOF)
                t->lines++;
    }
    wake_tty(t);
    return 0;
}

static long vt_ioctl(struct tty *t, uint64_t req, unsigned long arg)
{
    struct proc *p = current;
    switch (req) {
    case VT_OPENQRY: {                  /* the first console nobody has open (1: /dev/console's) */
        int n = 2;
        while (n <= NCONS && cons[n] && cons[n]->opens)
            n++;
        int32_t v = n <= NCONS ? n : -1;
        return put_user(v, arg);
    }
    case VT_GETSTATE: {                 /* the one shown, and which are open (bits 1..15) */
        uint16_t st[3], open = 0;
        for (int n = 1; n <= NCONS && n < 16; n++)
            if (cons[n] && (cons[n]->opens || n == 1))
                open |= (uint16_t)(1 << n);
        st[0] = (uint16_t)ep_cons[EP_SCREEN];
        st[1] = 0;
        st[2] = open;
        return copy_to_user(arg, st, sizeof st);
    }
    case VT_GETMODE:
        return copy_to_user(arg, &t->vt, sizeof t->vt);
    case VT_SETMODE: {
        char vt[sizeof t->vt];          /* (mode is its first field) */
        if (copy_from_user(vt, arg, sizeof vt))
            return -EFAULT;
        if (vt[0] != VT_AUTO && vt[0] != VT_PROCESS)
            return -EINVAL;             /* (and kept as it was, as Linux) */
        memcpy(&t->vt, vt, sizeof vt);
        t->vt_pid = t->vt.mode == VT_PROCESS ? p->tgid : 0;
        return 0;
    }
    case VT_ACTIVATE:
        return arg == 0 ? -ENXIO : tty_switch((int)arg);
    case VT_WAITACTIVE:
        if (arg < 1 || arg > NCONS)
            return -ENXIO;
        while (ep_cons[EP_SCREEN] != (int)arg)
            if (sleep_on(&ep_cons[EP_SCREEN]) < 0)
                return -EINTR;
        return 0;
    case VT_RELDISP:                    /* the holder's answer to a switch away (1: yes, 0: no) */
        if (arg == VT_ACKACQ)
            return 0;
        if (!t->vt_pending)
            return -EINVAL;
        int n = t->vt_pending;
        t->vt_pending = 0;
        return arg ? vt_complete(n) : 0;
    case VT_DISALLOCATE:
        return 0;
    }
    return -ENOTTY;
}

/* an orphaned process group: no member's parent in another group of the
   same session (no shell left to continue it after a stop) */
static int pgrp_orphaned(int pgid, int sid)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_UNUSED || q->state == P_ZOMBIE || q->pgid != pgid || !q->parent)
            continue;
        if (q->parent->pgid != pgid && q->parent->sid == sid)
            return 0;
    }
    return 1;
}

/* a background job changing its terminal (TIOCSPGRP, TCSETS*, TCFLSH):
   stopped by SIGTTOU unless it ignores or blocks that; -EIO from an
   orphaned group. As Linux's tty_check_change (the slave side only: the
   master is no one's controlling terminal) */
static long bg_change(struct tty *t, int master)
{
    struct proc *p = current;
    if (master || !p || p->ctty != t || !t->fg_pgrp || p->pgid == t->fg_pgrp)
        return 0;
    if (!signal_wanted(p, SIGTTOU))
        return 0;
    if (pgrp_orphaned(p->pgid, p->sid))
        return -EIO;
    signal_send_group(p->pgid, SIGTTOU);
    return -EINTR;
}
/* the screen and keyboard ioctls that change them: the caller's own
   terminal, or CAP_SYS_TTY_CONFIG, as Linux's vt_ioctl (any open console
   descriptor was enough: one leaked from a session switched the screen or
   took the keyboard, the second audit) */
static int vt_perm(struct tty *t)
{
    return current->ctty == t || capable(CAP_SYS_TTY_CONFIG);
}

/* KDSIGACCEPT: the process told when the keyboard asks for a console
   (Alt+Up: the keymap's KeyboardSignal, as Linux's default; systemd's
   kbrequest.target starts one), with the signal it chose */
static int kbreq_pid, kbreq_sig;
static uint64_t kbreq_start;            /* (its start: a reused pid is not it) */

void tty_kbrequest(void)
{
    struct proc *p = kbreq_pid ? proc_find(kbreq_pid) : 0;
    if (p && p->start_tick == kbreq_start)
        signal_send_process(p, kbreq_sig);
}


long tty_ioctl(struct tty *t, int master, uint64_t req, unsigned long arg)
{
    struct proc *p = current;
    long r;
    switch (req) {
    case TCSETS: case TCSETSW: case TCSETSF: case TCSETS2: case TCSETSW2: case TCSETSF2:
    case TCFLSH: case TIOCSPGRP:
        if ((r = bg_change(t, master)) < 0)
            return r;
        break;
    }
    switch (req) {
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
    case TCSETS2:
    case TCSETSW2:
    case TCSETSF2:
        r = set_termios(t, req, arg, req == TCSETS2 || req == TCSETSW2 || req == TCSETSF2);
        if (r == 0 && !master)
            host_notify(t);
        return r;
    /* modem lines: a tty-host's only (other ptys have none, as Linux's) */
    case TIOCMGET:
        if (!t->host)
            return -ENOTTY;
        return put_user(t->mctrl, arg);
    case TIOCMSET:
    case TIOCMBIS:
    case TIOCMBIC: {
        if (!t->host)
            return -ENOTTY;
        uint32_t v;
        if (get_user(v, arg))
            return -EFAULT;
        /* the slave sets DTR and RTS; the driver (master) the device's lines */
        uint32_t mask = master ? (TIOCM_CAR | TIOCM_RNG | TIOCM_DSR | TIOCM_CTS) : (TIOCM_DTR | TIOCM_RTS);
        uint32_t old = t->mctrl;
        v &= mask;
        t->mctrl = req == TIOCMSET ? (t->mctrl & ~mask) | v : req == TIOCMBIS ? t->mctrl | v : t->mctrl & ~v;
        if (t->mctrl != old && !master)
            host_notify(t);
        return 0;
    }
    case TTYHOST_ALIAS:
        if (!master)
            return -ENOTTY;
        return host_alias(t, arg);
    case 0x5405: {                      /* TCGETA: the old struct termio (shorts, 8 c_cc; powerpc's 10): read only */
#ifdef ARCH_PPC_ABI
        struct { uint16_t i, o, c, l; uint8_t line, cc[10]; } __attribute__((packed)) o;
#else
        struct { uint16_t i, o, c, l; uint8_t line, cc[8]; } __attribute__((packed)) o;
#endif
        struct ktermios k = t->tio;
#ifdef ARCH_OWN_ABI
        arch_termios_out(&k);
#endif
        o.i = (uint16_t)k.c_iflag, o.o = (uint16_t)k.c_oflag;
        o.c = (uint16_t)k.c_cflag, o.l = (uint16_t)k.c_lflag;
#ifdef ARCH_PPC_ABI                     /* (its struct termios has c_cc first, c_line after) */
        memcpy(o.cc, &k.c_line, sizeof o.cc);
        o.line = (&k.c_line)[19];
#else
        o.line = k.c_line;
        memcpy(o.cc, k.c_cc, sizeof o.cc);
#endif
        return copy_to_user(arg, &o, sizeof o) ? -EFAULT : 0;
    }
    case TCGETS: case TCGETS2: {
        struct { struct ktermios tio; uint8_t pad[ARCH_TERMIOS_PAD]; uint32_t ispeed, ospeed; } out;
        memset(&out, 0, sizeof out);
        out.tio = t->tio;
        uint32_t code = t->tio.c_cflag & CBAUD;
        uint32_t icode = (t->tio.c_cflag & CIBAUD) >> 16;
        out.ospeed = code == BOTHER ? t->ospeed : baud(code);
        out.ispeed = !icode ? out.ospeed : icode == BOTHER ? t->ispeed : baud(icode);
#ifdef ARCH_OWN_ABI
        arch_termios_out(&out.tio);
#endif
        return copy_to_user(arg, &out, req == TCGETS ? sizeof out.tio + ARCH_TERMIOS_PAD : sizeof out);
    }
    case TCFLSH:
        if (arg == 0 || arg == 2) {
            t->rhead = t->rtail;
            t->lines = 0;
            t->elen = 0;
        }
        return 0;
    case KDSETMODE:                     /* the console on the screen: text, or a program's graphics */
        if (!t->cons || master)
            return -ENOTTY;
        if (!vt_perm(t))
            return -EPERM;
        if (arg > 1)
            return -EINVAL;
        t->graphics = (int)arg;
        screen_set_graphics(t->cons, (int)arg);
        return 0;
    case KDSIGACCEPT:
        if (!t->cons || master)
            return -ENOTTY;
        if (!vt_perm(t) || !capable(CAP_KILL))
            return -EPERM;
        if (arg < 1 || arg > NSIG || arg == SIGKILL)
            return -EINVAL;
        kbreq_pid = proc_leader(p)->pid;
        kbreq_start = proc_leader(p)->start_tick;
        kbreq_sig = (int)arg;
        return 0;
    case KDGETMODE:
        if (!t->cons || master)
            return -ENOTTY;
        return put_user(t->graphics, arg);
    case KDSKBMODE:                     /* the keyboard: characters, codes, or nothing (K_OFF) */
        if (!t->cons || master)
            return -ENOTTY;
        if (!vt_perm(t))
            return -EPERM;
        if (arg > K_OFF)
            return -EINVAL;
        t->kbmode = (int)arg;
        return 0;
    case KDGKBMODE:
        if (!t->cons || master)
            return -ENOTTY;
        return put_user(t->kbmode, arg);
    case KDGKBENT: {                    /* struct kbentry { u8 table, index; u16 value; } */
        if (!t->cons || master)
            return -ENOTTY;
        uint8_t e[2];                   /* table, index in; the value out after them */
        if (copy_from_user(e, arg, 2))
            return -EFAULT;
        uint16_t v = keymap_entry(e[0], e[1]);
        return put_user(v, arg + 2);
    }
    case KDGKBSENT: {                   /* struct kbsentry { u8 func; u8 string[512]; } */
        if (!t->cons || master)
            return -ENOTTY;
        uint8_t func;
        if (get_user(func, arg))
            return -EFAULT;
        const char *s = keymap_string(func);
        return copy_to_user(arg + 1, s, strlen(s) + 1);
    }
    case KDGKBTYPE: {                   /* "is this a console?" (chvt, openvt ask): a 101-key one */
        if (!t->cons || master)
            return -ENOTTY;
        uint8_t kb = 0x02;              /* KB_101 */
        return put_user(kb, arg);
    }
    /* virtual terminals: the screen's consoles */
    case VT_OPENQRY:
    case VT_GETSTATE:
    case VT_GETMODE:
    case VT_SETMODE:
    case VT_ACTIVATE:
    case VT_WAITACTIVE:
    case VT_RELDISP:
    case VT_DISALLOCATE:
        if (!t->cons || master)
            return -ENOTTY;
        if (req != VT_OPENQRY && req != VT_GETSTATE && req != VT_GETMODE && !vt_perm(t))
            return -EPERM;
        return vt_ioctl(t, req, arg);
    case TIOCGWINSZ:
        return copy_to_user(arg, t->winsize, sizeof t->winsize);
    case TIOCSWINSZ: {
        uint16_t ws[4];
        if (copy_from_user(ws, arg, sizeof ws))
            return -EFAULT;
        memcpy(t->winsize, ws, sizeof ws);
        signal_send_group(t->fg_pgrp, SIGWINCH);
        return 0;
    }
    case TIOCGPGRP: {
        /* as Linux: only of one's controlling terminal (or through a pty's
           master); a shell started on a terminal that is not its own
           (busybox init's children: their own session, no controlling
           terminal) learns from ENOTTY to do without job control */
        if (!master && p->ctty != t)
            return -ENOTTY;
        int32_t g = pid_vnr(t->fg_pgrp);
        return put_user(g, arg);
    }
    case TIOCSPGRP: {
        /* as Linux: of one's controlling terminal, in one's own session
           (through the master too), to a group of that session: else ^C
           on a pty would signal any group, pid 1's included */
        if (p->ctty != t || !t->sid || t->sid != p->sid)
            return -ENOTTY;
        int32_t want;
        if (get_user(want, arg))
            return -EFAULT;
        if (want < 0)
            return -EINVAL;
        int g = pid_global(want);
        if (!g)
            return -ESRCH;              /* (no such group the caller can see) */
        int found = 0;
        for (int i = 0; i < proc_hi; i++)
            if (procs[i].state != P_UNUSED && procs[i].pgid == g) {
                if (procs[i].sid != p->sid)
                    return -EPERM;
                found = 1;
            }
        if (!found)
            return -ESRCH;
        t->fg_pgrp = g;
        return 0;
    }
    case TIOCGSID: {
        if (!master && p->ctty != t)
            return -ENOTTY;
        if (!t->sid)
            return -ENOTTY;
        int32_t sid = pid_vnr(t->sid);
        return put_user(sid, arg);
    }
    case FIONREAD:
    case TIOCOUTQ: {
        int32_t n = 0;
        if (req == FIONREAD && master) {
            n = (int32_t)(t->mtail - t->mhead);
        } else if (req == FIONREAD && ready(t)) {
            for (uint64_t i = t->rhead; i < t->rtail; i++)
                if (t->ring[i % TTY_RING] != TTY_EOF)
                    n++;
        }
        return put_user(n, arg);
    }
    case TIOCSCTTY:
        /* a session leader without one takes this terminal as its
           controlling one; another session's only with arg 1 and
           CAP_SYS_ADMIN (as Linux: that session loses it) */
        if (p->sid == p->pid && t->sid == p->sid && p->ctty == t)
            return 0;
        if (p->sid != p->pid || p->ctty)
            return -EPERM;
        if (t->sid) {
            if (arg != 1 || !capable(CAP_SYS_ADMIN))
                return -EPERM;
            for (int i = 0; i < proc_hi; i++)
                if (procs[i].state != P_UNUSED && procs[i].ctty == t)
                    procs[i].ctty = 0;
        }
        p->ctty = t;
        t->sid = p->sid;
        t->fg_pgrp = p->pgid;
        return 0;
    case TIOCNOTTY:
        if (p->ctty != t)
            return -ENOTTY;             /* (as Linux: not one's controlling terminal) */
        if (p->sid == p->pid) {
            /* the session leader: the session loses it, the terminal is
               free for another (SIGHUP, SIGCONT to its foreground, as
               Linux's disassociate_ctty) */
            if (t->fg_pgrp > 0) {
                signal_send_group(t->fg_pgrp, SIGHUP);
                signal_send_group(t->fg_pgrp, SIGCONT);
            }
            for (int i = 0; i < proc_hi; i++)
                if (procs[i].state != P_UNUSED && procs[i].sid == p->sid && procs[i].ctty == t)
                    procs[i].ctty = 0;
            t->sid = 0;
            t->fg_pgrp = 0;
            return 0;
        }
        p->ctty = 0;
        return 0;
    case 0x80045438:                    /* TIOCGPKT */
        if (!master)
            return -ENOTTY;
        {
            int32_t on = t->packet;
            return put_user(on, arg);
        }
    case 0x5420: {                      /* TIOCPKT: packet mode on or off (a tty-host's stays on) */
        if (!master)
            return -ENOTTY;
        int32_t on;
        if (get_user(on, arg))
            return -EFAULT;
        t->packet = on != 0 || t->host;
        if (!t->packet)
            t->pktctl = 0;
        return 0;
    }
    case TIOCGPTN:
        if (!master)
            return -ENOTTY;
        return put_user(t->index, arg);
    case TIOCSPTLCK: {
        if (!master)
            return -ENOTTY;
        int32_t lock;
        if (get_user(lock, arg))
            return -EFAULT;
        t->locked = lock != 0;
        return 0;
    }
    }
    return -ENOTTY;                     /* (as Linux: not a terminal request) */
}
