/* Rainyday ppc64le: powerpc's own numbers for ioctls and terminal modes, made
   into those the kernel has inside (asm/abi.h). */
#include <stdint.h>
#include "asm/abi.h"
#include "asm/ioctls.h"
#include "../../tty.h"
#include "../../lib/string.h"

/* 't' and 'f' (after sgttyb): numbers of its own, whole */
static const struct { uint32_t its, common; } own[] = {
    { 0x20006601, FIOCLEX }, { 0x20006602, FIONCLEX }, { 0x8004667D, FIOASYNC }, { 0x8004667E, FIONBIO },
    { 0x4004667F, FIONREAD },
    { 0x402C7413, TCGETS2 }, { 0x802C7414, TCSETS2 }, { 0x802C7415, TCSETSW2 }, { 0x802C7416, TCSETSF2 },
    { 0x2000741D, 0x5409 }, { 0x2000741E, 0x540A }, { 0x2000741F, TCFLSH },    /* TCSBRK, TCXONC */
    { 0x80087467, TIOCSWINSZ }, { 0x40087468, TIOCGWINSZ }, { 0x40047473, TIOCOUTQ },
    { 0x80047476, TIOCSPGRP }, { 0x40047477, TIOCGPGRP }, { 0x20005441, TIOCGPTPEER },
    { 0x40147417, 0x5405 }, { 0x5405, 0xFFFFFFFFu },     /* TCGETA; that number: nothing here */
};

uint64_t arch_ioctl(uint64_t r)
{
    uint32_t req = (uint32_t)r, dir = req >> 29;
    for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++)
        if (own[i].its == req)
            return own[i].common;
    if (!dir)                           /* (one from before they were made of parts) */
        return req;
    /* 3 bits of direction (none 1, read 2, write 4) and 13 of size: elsewhere 2 (write 1, read 2) and 14 */
    return (req & 0x1FFFFFFF) | (dir & 2 ? 2u << 30 : 0) | (dir & 4 ? 1u << 30 : 0);
}

/* ---- struct termios ---- */

struct pair { uint32_t its, common; };
/* the flags that differ, bit by bit (its: powerpc's) */
static const struct pair iflag[] = { { 0x0200, 0x0400 }, { 0x0400, 0x1000 }, { 0x1000, 0x0200 } };     /* IXON, IXOFF, IUCLC */
static const struct pair oflag[] = {
    { 0x2, 0x4 }, { 0x4, 0x2 },                         /* ONLCR, OLCUC */
    { 0x100, 0x100 }, { 0x200, 0 }, { 0x400, 0x800 }, { 0x800, 0x1000 }, { 0x1000, 0x200 }, { 0x2000, 0x400 },
    { 0x4000, 0x8000 }, { 0x8000, 0x2000 }, { 0x10000, 0x4000 },
};
static const struct pair cflag[] = {
    { 0x100, 0x10 }, { 0x200, 0x20 }, { 0x400, 0x40 }, { 0x800, 0x80 }, { 0x1000, 0x100 }, { 0x2000, 0x200 },
    { 0x4000, 0x400 }, { 0x8000, 0x800 },               /* CSIZE, CSTOPB, CREAD, PARENB, PARODD, HUPCL, CLOCAL */
};
static const struct pair lflag[] = {
    { 0x80, 0x1 }, { 0x100, 0x2 }, { 0x4000, 0x4 }, { 0x8, 0x8 }, { 0x2, 0x10 }, { 0x4, 0x20 }, { 0x10, 0x40 },
    { 0x80000000, 0x80 }, { 0x400000, 0x100 }, { 0x40, 0x200 }, { 0x20, 0x400 }, { 0x1, 0x800 }, { 0x800000, 0x1000 },
    { 0x20000000, 0x4000 }, { 0x400, 0x8000 }, { 0x10000000, 0x10000 },
};
/* c_cc: where each of powerpc's is elsewhere */
static const uint8_t cc[17] = { 0, 1, 2, 3, 4, 6, 11, 5, 16, 7, 14, 12, 10, 8, 9, 15, 13 };

#define N(a) (sizeof(a) / sizeof(a)[0])

static uint32_t swap(uint32_t v, const struct pair *p, unsigned n, int in)
{
    uint32_t known = 0, r = 0;
    for (unsigned i = 0; i < n; i++) {
        uint32_t from = in ? p[i].its : p[i].common, to = in ? p[i].common : p[i].its;
        known |= from;
        if (from && (v & from) == from)
            r |= to;
    }
    return r | (v & ~known);
}

/* a speed's code: up to 15 alike; then 57600 on from 16, and "other" 31 */
static uint32_t speed_in(uint32_t c)
{
    return c < 16 ? c : c == 31 ? 0x1000 : 0x1001 + (c - 16);
}

static uint32_t speed_out(uint32_t c)
{
    return c < 16 ? c : c == 0x1000 ? 31 : 16 + ((c - 0x1001) & 15);
}

void arch_termios_in(struct ktermios *k)
{
    uint8_t c[20];
    memcpy(c, &k->c_line, 20);          /* here: 19 characters, then the line's number */
    memset(&k->c_line, 0, 20);
    k->c_line = c[19];
    for (unsigned i = 0; i < N(cc); i++)
        k->c_cc[cc[i]] = c[i];
    k->c_iflag = swap(k->c_iflag, iflag, N(iflag), 1);
    k->c_oflag = swap(k->c_oflag, oflag, N(oflag), 1);
    k->c_lflag = swap(k->c_lflag, lflag, N(lflag), 1);
    uint32_t f = k->c_cflag;
    k->c_cflag = swap(f & 0xFF00, cflag, N(cflag), 1) | (f & 0xFF000000) | speed_in(f & 0xFF) | speed_in(f >> 16 & 0xFF) << 16;
}

void arch_termios_out(struct ktermios *k)
{
    uint8_t c[20] = { 0 };
    for (unsigned i = 0; i < N(cc); i++)
        c[i] = k->c_cc[cc[i]];
    c[19] = k->c_line;
    memcpy(&k->c_line, c, 20);
    k->c_iflag = swap(k->c_iflag, iflag, N(iflag), 0);
    k->c_oflag = swap(k->c_oflag, oflag, N(oflag), 0);
    k->c_lflag = swap(k->c_lflag, lflag, N(lflag), 0);
    uint32_t f = k->c_cflag;
    k->c_cflag = swap(f & 0xFF0, cflag, N(cflag), 0) | (f & 0xE0000000) | speed_out(f & 0x100F) | speed_out(f >> 16 & 0x100F) << 16;
}
