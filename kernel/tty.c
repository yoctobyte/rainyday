/* Gibux: the terminal on the serial console. A small line discipline:
   canonical mode (line editing: erase, kill, word erase, end of file) or raw,
   echo, CR/NL mapping, and the signal keys for the foreground process group. */
#include <stdint.h>
#include "fs.h"
#include "proc.h"
#include "errno.h"
#include "console.h"
#include "lib/string.h"

/* struct termios as the kernel's TCGETS sees it (36 bytes) */
struct ktermios {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[19];
};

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

#define TCGETS     0x5401
#define TCSETS     0x5402
#define TCSETSW    0x5403
#define TCSETSF    0x5404
#define TIOCSCTTY  0x540E
#define TIOCGPGRP  0x540F
#define TIOCSPGRP  0x5410
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define FIONREAD   0x541B
#define TIOCNOTTY  0x5422
#define TIOCGSID   0x5429

static struct ktermios tio = {
    .c_iflag = ICRNL | 0002000,                 /* ICRNL IXON */
    .c_oflag = OPOST | ONLCR,
    .c_cflag = 0000277,                         /* B38400 CS8 CREAD */
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN,
    .c_cc = { 3, 034, 0177, 025, 4, 0, 1, 0, 021, 023, 032, 0, 022, 017, 027, 026, 0 },
};

static uint16_t winsize[4] = { 24, 80, 0, 0 };
static int fg_pgrp = 1;

/* bytes ready for read(); EOF_MARK is a ^D that ends a canonical read */
#define RING 4096
#define EOF_MARK 0x100
static uint16_t ring[RING];
static uint64_t rhead, rtail;           /* rtail - rhead bytes ready */
static int lines;                       /* complete lines (or EOF marks) in the ring */

/* the line being edited (canonical mode) */
static char edit[1024];
static int elen;

static void ring_put(uint16_t c)
{
    if (rtail - rhead < RING)
        ring[rtail++ % RING] = c;
}

static void out(char c)
{
    if ((tio.c_oflag & OPOST) && (tio.c_oflag & ONLCR) && c == '\n')
        console_putraw('\r');
    console_putraw(c);
}

static void echo_char(char c)
{
    if (!(tio.c_lflag & ECHO))
        return;
    unsigned char u = (unsigned char)c;
    if ((tio.c_lflag & ECHOCTL) && (u < 32 || u == 127) && c != '\n' && c != '\t') {
        out('^');
        out(u == 127 ? '?' : (char)(u + 64));
    } else {
        out(c);
    }
}

static void erase_one(void)
{
    if (!elen)
        return;
    unsigned char u = (unsigned char)edit[--elen];
    if (tio.c_lflag & ECHO) {
        int w = (u < 32 || u == 127) && (tio.c_lflag & ECHOCTL) ? 2 : 1;
        while (w--) {
            out('\b');
            out(' ');
            out('\b');
        }
    }
}

static void line_done(int eof)
{
    for (int i = 0; i < elen; i++)
        ring_put((unsigned char)edit[i]);
    if (eof)
        ring_put(EOF_MARK);
    elen = 0;
    lines++;
}

void tty_input(char c)
{
    unsigned char u = (unsigned char)c;
    if (u == '\r' && (tio.c_iflag & IGNCR))
        return;
    if (u == '\r' && (tio.c_iflag & ICRNL))
        c = '\n', u = '\n';
    else if (u == '\n' && (tio.c_iflag & INLCR))
        c = '\r', u = '\r';

    if (tio.c_lflag & ISIG) {
        int sig = 0;
        if (u == tio.c_cc[VINTR])
            sig = SIGINT;
        else if (u == tio.c_cc[VQUIT])
            sig = SIGQUIT;
        else if (u == tio.c_cc[VSUSP])
            sig = SIGTSTP;
        if (sig) {
            echo_char(c);
            elen = 0;
            rhead = rtail;
            lines = 0;
            signal_send_group(fg_pgrp, sig);
            goto wake;
        }
    }

    if (tio.c_lflag & ICANON) {
        if (u == tio.c_cc[VERASE] || u == '\b') {
            erase_one();
            return;
        }
        if (u == tio.c_cc[VWERASE] && (tio.c_lflag & IEXTEN)) {
            while (elen && edit[elen - 1] == ' ')
                erase_one();
            while (elen && edit[elen - 1] != ' ')
                erase_one();
            return;
        }
        if (u == tio.c_cc[VKILL]) {
            while (elen)
                erase_one();
            return;
        }
        if (u == tio.c_cc[VEOF]) {
            line_done(1);
            goto wake;
        }
        if (u == '\n') {
            if (elen < (int)sizeof edit)
                edit[elen++] = c;
            if ((tio.c_lflag & ECHO) || (tio.c_lflag & ECHONL))
                out('\n');
            line_done(0);
            goto wake;
        }
        if (elen < (int)sizeof edit - 1) {
            edit[elen++] = c;
            echo_char(c);
        }
        return;
    }

    ring_put(u);
    echo_char(c);
wake:
    wakeup(&tio);
    wakeup(&poll_chan);
}

static int ready(void)
{
    if (tio.c_lflag & ICANON)
        return lines > 0;
    return rtail != rhead;
}

int tty_poll(void)
{
    return (ready() ? POLLIN : 0) | POLLOUT;
}

long tty_read(char *buf, uint64_t n, int nonblock)
{
    if (n == 0)
        return 0;
    while (!ready()) {
        if (!(tio.c_lflag & ICANON) && tio.c_cc[VMIN] == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (sleep_on(&tio) < 0)
            return -EINTR;
    }
    uint64_t done = 0;
    if (tio.c_lflag & ICANON) {
        while (done < n && rhead != rtail) {
            uint16_t c = ring[rhead % RING];
            if (c == EOF_MARK) {
                if (done == 0) {        /* the ^D on its own: end of file */
                    rhead++;
                    lines--;
                }
                break;                  /* else stop before it: next read gets it */
            }
            rhead++;
            buf[done++] = (char)c;
            if (c == '\n') {
                lines--;
                break;
            }
        }
        /* a ^D after text ends that line too */
        if (done && rhead != rtail && ring[rhead % RING] == EOF_MARK &&
            buf[done - 1] != '\n') {
            rhead++;
            lines--;
        }
    } else {
        while (done < n && rhead != rtail) {
            uint16_t c = ring[rhead++ % RING];
            if (c != EOF_MARK)
                buf[done++] = (char)c;
        }
    }
    return (long)done;
}

long tty_write(const char *buf, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
        out(buf[i]);
    return (long)n;
}

int tty_fg_pgrp(void)
{
    return fg_pgrp;
}

void tty_set_pgrp(int pgid)
{
    fg_pgrp = pgid;
}

long tty_ioctl(uint64_t req, uint64_t arg)
{
    struct proc *p = current;
    switch (req) {
    case TCGETS:
        if (!uvm_range_ok(p, arg, sizeof tio))
            return -EFAULT;
        memcpy((void *)arg, &tio, sizeof tio);
        return 0;
    case TCSETS:
    case TCSETSW:
    case TCSETSF: {
        if (!uvm_range_ok(p, arg, sizeof tio))
            return -EFAULT;
        int was_canon = tio.c_lflag & ICANON;
        memcpy(&tio, (void *)arg, sizeof tio);
        if (req == TCSETSF) {
            rhead = rtail;
            lines = 0;
            elen = 0;
        } else if (was_canon && !(tio.c_lflag & ICANON)) {
            /* leaving canonical mode: what was typed becomes readable */
            for (int i = 0; i < elen; i++)
                ring_put((unsigned char)edit[i]);
            elen = 0;
            lines = 0;
        } else if (!was_canon && (tio.c_lflag & ICANON)) {
            lines = 0;
            for (uint64_t i = rhead; i < rtail; i++)
                if (ring[i % RING] == '\n' || ring[i % RING] == EOF_MARK)
                    lines++;
        }
        wakeup(&tio);
        return 0;
    }
    case TIOCGWINSZ:
        if (!uvm_range_ok(p, arg, sizeof winsize))
            return -EFAULT;
        memcpy((void *)arg, winsize, sizeof winsize);
        return 0;
    case TIOCSWINSZ:
        if (!uvm_range_ok(p, arg, sizeof winsize))
            return -EFAULT;
        memcpy(winsize, (void *)arg, sizeof winsize);
        return 0;
    case TIOCGPGRP:
        if (!uvm_range_ok(p, arg, 4))
            return -EFAULT;
        *(int32_t *)arg = fg_pgrp;
        return 0;
    case TIOCSPGRP:
        if (!uvm_range_ok(p, arg, 4))
            return -EFAULT;
        fg_pgrp = *(int32_t *)arg;
        return 0;
    case TIOCGSID:
        if (!uvm_range_ok(p, arg, 4))
            return -EFAULT;
        *(int32_t *)arg = 1;
        return 0;
    case FIONREAD: {
        if (!uvm_range_ok(p, arg, 4))
            return -EFAULT;
        int32_t n = 0;
        if (ready())
            for (uint64_t i = rhead; i < rtail; i++)
                if (ring[i % RING] != EOF_MARK)
                    n++;
        *(int32_t *)arg = n;
        return 0;
    }
    case TIOCSCTTY:
    case TIOCNOTTY:
        return 0;
    }
    return -EINVAL;
}
