/* Nilix: terminals (tty.c): the serial console and pseudo-terminals. */
#ifndef NILIX_TTY_H
#define NILIX_TTY_H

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

struct tty {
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
};

extern struct tty console_tty;

/* KDSKBMODE: what the keyboard types into the console */
#define K_RAW       0                   /* scan codes as the keyboard sends them (set 1) */
#define K_XLATE     1                   /* characters */
#define K_MEDIUMRAW 2                   /* key codes, 0x80 on release */
#define K_UNICODE   3                   /* characters (UTF-8) */
#define K_OFF       4                   /* nothing: a display server reads evdev */
extern int console_kbmode;

void tty_init(void);
void tty_input(struct tty *t, char c);
long tty_read(struct tty *t, char *buf, uint64_t n, int nonblock);
long tty_write(struct tty *t, const char *buf, uint64_t n);
long tty_ioctl(struct tty *t, int master, uint64_t req, unsigned long arg);
int tty_poll(struct tty *t);
void tty_slave_ref(struct tty *t, int delta);

struct tty *pty_open_master(void);
struct tty *pty_slave(int index);
void pty_close_master(struct tty *t);
long pty_master_read(struct tty *t, char *buf, uint64_t n, int nonblock);
long pty_master_write(struct tty *t, const char *buf, uint64_t n);
int pty_master_poll(struct tty *t);

#endif
