/* Rainyday: terminals (tty.c): consoles and pseudo-terminals.

   Consoles 1..NCONS are terminals of their own (/dev/ttyN; /dev/console
   is console 1, where the kernel's messages go). Endpoints show them: the
   screen with the keyboard, and each serial port. An endpoint is attached
   to one console at a time, and a console may have several, which all show
   its output and all type into it. By default the screen and the first
   serial port are both on console 1 (one console, as before). The screen
   moves to another console with VT_ACTIVATE (chvt) or Alt+F1..F12, a serial
   port with /sys/class/tty/ttySk/rainyday_console, and at boot with
   rainyday.console=screen:1,ttyS0:1,ttyS1:2. */
#ifndef RAINYDAY_TTY_H
#define RAINYDAY_TTY_H

#include <stdint.h>
#include "config.h"

/* struct termios as the kernel's TCGETS sees it (36 bytes) */
struct ktermios {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[19];
};

#define TTY_RING CONFIG_TTY_RING        /* the profile's size (Makefile default 4096) */
#define TTY_EOF  0x100                  /* a ^D in the input ring */
#define NPTY     32
#define NCONS    CONFIG_NCONS           /* consoles, made when first used */
#define NSERIAL  4                      /* serial ports (ttyS0..3) */
#define EP_SCREEN 0                     /* endpoints: the screen, then serial port k at 1 + k */
#define NEP      (1 + NSERIAL)

struct tty {
    int polled;                         /* tty_poll or pty_master_poll looked since the last poll wakeup */
    struct ktermios tio;
    uint32_t ispeed, ospeed;            /* when c_cflag says BOTHER (termios2) */
    uint16_t winsize[4];
    int fg_pgrp, sid;                   /* foreground group; session (0: none) */
    int index;                          /* pty number, -1 for the console */
    uint32_t rdev;
    void (*out)(struct tty *t, char c); /* where output goes */
    /* input ready for read() */
    uint16_t ring[TTY_RING];
    uint64_t rhead, rtail;
    int lines;
    char edit[1024];                    /* the line being edited (canonical mode) */
    int elen;
    /* pty: the slave's output, for the master to read */
    char mring[TTY_RING];
    uint64_t mhead, mtail;
    int locked, master_open, master_closed;
    int slave_refs, slave_ever;
    /* a console: its number (0: a pty), its open files, and what a
       display server set (KDSETMODE, KDSKBMODE, VT_SETMODE) */
    int cons, opens;
    int graphics, kbmode;
    struct { char mode, waitv; short relsig, acqsig, frsig; } vt;
    int vt_pid;                         /* who took it (VT_PROCESS) */
    int vt_pending;                     /* a switch to this console waits for VT_RELDISP */
};

extern struct tty console_tty;

struct tty *tty_cons(int n, int create);        /* console n (0: none, or no memory) */
int tty_ep_console(int ep);                     /* the console an endpoint is on (0: none) */
int tty_attach(int ep, int n);                  /* endpoint ep to console n (0: none) */
int tty_switch(int n);                          /* the screen to console n (VT_ACTIVATE) */
void tty_cons_putc(int n, char c);              /* raw output on console n */
void tty_keyboard_input(char c);
void tty_serial_input(int k, char c);
void tty_screen_reply(int n, char c);           /* the screen's answer to a query (ESC [6n) */
void tty_kbrequest(void);                       /* Alt+Up: KDSIGACCEPT's process signalled */
int tty_kbmode(void);                           /* the keyboard's console's KDSKBMODE */
int console_param(const char *s);               /* rainyday.console= */

/* KDSKBMODE: what the keyboard types into the console */
#define K_RAW       0                   /* scan codes as the keyboard sends them (set 1) */
#define K_XLATE     1                   /* characters */
#define K_MEDIUMRAW 2                   /* key codes, 0x80 on release */
#define K_UNICODE   3                   /* characters (UTF-8) */
#define K_OFF       4                   /* nothing: a display server reads evdev */

void tty_init(void);
void tty_input(struct tty *t, char c);
long tty_read(struct tty *t, char *buf, uint64_t n, int nonblock);
long tty_write(struct tty *t, const char *buf, uint64_t n);
long tty_ioctl(struct tty *t, int master, uint64_t req, unsigned long arg);
int tty_poll(struct tty *t);
void tty_slave_ref(struct tty *t, int delta);
void tty_proc_exit(int tgid);                   /* its VT_SETMODE hold goes */

struct tty *pty_open_master(void);
struct tty *pty_slave(int index);
void pty_close_master(struct tty *t);
long pty_master_read(struct tty *t, char *buf, uint64_t n, int nonblock);
long pty_master_write(struct tty *t, const char *buf, uint64_t n);
int pty_master_poll(struct tty *t);

#endif
