/* Rainyday mips: its own numbers for errors, open flags, mmap's, sockets, ioctls,
   resources, and terminals' modes (IRIX's, as Linux took them over), made
   into those the kernel has inside and back: a call's arguments once, at its
   entry (tf->arg), its result at its exit; what is in memory where the
   portable code reads it (asm/abi.h). */
#include <stdint.h>
#include "asm/abi.h"
#include "asm/ioctls.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../tty.h"
#include "../../proc.h"
#include "../../uaccess.h"
#include "../../lib/string.h"

/* ---- errors: alike up to 34 (ERANGE) ---- */

static const uint16_t errs[] = {        /* from 35 (EDEADLK) on: the common number's */
    45, 78, 46, 89, 93, 90, 0, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 50, 51, 52, 53, 54, 55, 0, 59, 60, 61, 62, 63, 64,
    65, 66, 67, 68, 69, 70, 71, 74, 73, 77, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 91, 92, 94, 95, 96, 97, 98, 99, 120,
    121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 143, 144, 145, 146, 147, 148, 149, 150, 151,
    135, 137, 138, 139, 140, 1133, 159, 160, 158, 161, 162, 163, 164, 165, 166, 167, 168,
};
#define NERR ((int)(sizeof errs / sizeof errs[0]))
_Static_assert(NERR == 133 - 35 + 1, "EHWPOISON is the last");

int errno_out(int e)
{
    return e >= 35 && e < 35 + NERR && errs[e - 35] ? errs[e - 35] : e;
}

int errno_in(int e)
{
    for (int i = 0; e >= 35 && i < NERR; i++)
        if (errs[i] == e)
            return 35 + i;
    return e;
}

/* ---- open(2)'s flags ---- */

static const struct { uint32_t its, common; } oflags[] = {
    { 0x0008, 02000 }, { 0x0010, 010000 }, { 0x0080, 04000 }, { 0x0100, 0100 }, { 0x0200, 01000 }, { 0x0400, 0200 },
    { 0x0800, 0400 }, { 0x1000, 020000 }, { 0x2000, 0100000 }, { 0x4000, 04000000 }, { 0x8000, 040000 },
};
#define NOFLAGS (sizeof oflags / sizeof oflags[0])

uint32_t oflags_in(uint32_t f)
{
    uint32_t r = f & ~0xFFF8u;          /* (the rest alike: O_ACCMODE, O_DIRECTORY and up) */
    for (unsigned i = 0; i < NOFLAGS; i++)
        r |= f & oflags[i].its ? oflags[i].common : 0;
    return r;
}

uint32_t oflags_out(uint32_t f)
{
    uint32_t r = f;
    for (unsigned i = 0; i < NOFLAGS; i++)
        r &= ~oflags[i].common;
    for (unsigned i = 0; i < NOFLAGS; i++)
        r |= f & oflags[i].common ? oflags[i].its : 0;
    return r;
}

/* ---- a call's arguments ---- */

enum { OPEN = 1, SOCKTYPE, RLIMIT, HOW, FCNTL, SOCKOPT, PIPE };
static const struct { uint16_t nr; uint8_t arg, kind; } args[] = {
    { __NR_open, 1, OPEN }, { __NR_openat, 2, OPEN }, { __NR_pipe2, 1, OPEN }, { __NR_eventfd2, 1, OPEN },
    { __NR_signalfd4, 3, OPEN }, { __NR_timerfd_create, 1, OPEN }, { __NR_inotify_init1, 0, OPEN },
    { __NR_epoll_create1, 0, OPEN }, { __NR_accept4, 3, OPEN }, { __NR_mq_open, 1, OPEN }, { __NR_pidfd_open, 1, OPEN },
    { __NR_dup3, 2, OPEN }, { __NR_open_by_handle_at, 2, OPEN },
    { __NR_socket, 1, SOCKTYPE }, { __NR_socketpair, 1, SOCKTYPE },
    { __NR_getrlimit, 0, RLIMIT }, { __NR_setrlimit, 0, RLIMIT }, { __NR_prlimit64, 1, RLIMIT },
    { __NR_rt_sigprocmask, 0, HOW }, { __NR_fcntl, 1, FCNTL },
    { __NR_setsockopt, 1, SOCKOPT }, { __NR_getsockopt, 1, SOCKOPT }, { __NR_pipe, 0, PIPE },
};

/* SOL_SOCKET's options, those that are not the common ones */
static uint32_t sockopt(uint32_t o)
{
    static const struct { uint16_t its, common; } opts[] = {
        { 0x0001, 1 }, { 0x0004, 2 }, { 0x0008, 9 }, { 0x0010, 5 }, { 0x0020, 6 }, { 0x0080, 13 }, { 0x0100, 10 },
        { 0x0200, 15 }, { 0x1001, 7 }, { 0x1002, 8 }, { 0x1003, 19 }, { 0x1004, 18 }, { 0x1005, 21 }, { 0x1006, 20 },
        { 0x1007, 4 }, { 0x1008, 3 }, { 0x1009, 30 }, { 0x1028, 38 }, { 0x1029, 39 },
        { 17, 16 }, { 18, 17 }, { 30, 31 }, { 31, 32 }, { 14, 14 }, { 11, 11 }, { 12, 12 },
    };
    for (unsigned i = 0; i < sizeof opts / sizeof opts[0]; i++)
        if (opts[i].its == o)
            return opts[i].common;
    return o < 25 ? 0xFFFF : o;         /* (no such option here) */
}

static uint32_t rlimit(uint32_t r)      /* 5 to 9: NOFILE, AS, RSS, NPROC, MEMLOCK */
{
    static const uint8_t common[5] = { 7, 9, 5, 6, 8 };
    return r >= 5 && r <= 9 ? common[r - 5] : r;
}

static uint32_t fcntl_cmd(uint32_t c)
{
    static const uint8_t cmd[][2] = {
        { 14, 5 }, { 6, 6 }, { 7, 7 }, { 33, 12 }, { 34, 13 }, { 35, 14 }, { 24, 8 }, { 23, 9 }, { 5, 0xFF }, { 8, 0xFF },
        { 9, 0xFF }, { 12, 0xFF }, { 13, 0xFF },
    };
    for (unsigned i = 0; i < sizeof cmd / sizeof cmd[0]; i++)
        if (cmd[i][0] == c)
            return cmd[i][1];
    return c;
}

/* call nr's numbers made the common ones, in place (args_in, and socketcall's from memory) */
void arch_args_in(uint32_t nr, uint32_t *a, uint32_t sp)
{
    for (unsigned i = 0; i < sizeof args / sizeof args[0]; i++) {
        if (args[i].nr != nr)
            continue;
        uint32_t *v = &a[args[i].arg];
        switch (args[i].kind) {
        case OPEN:     *v = oflags_in(*v); break;
        case SOCKTYPE: *v = oflags_in(*v & ~15u) | (uint32_t)socktype_out((int)(*v & 15)); break;
        case RLIMIT:   *v = rlimit(*v); break;
        case HOW:      *v -= 1; break;
        case FCNTL:
            if (*v == 4)                /* F_SETFL */
                a[2] = oflags_in(a[2]);
            *v = fcntl_cmd(*v);
            break;
        case SOCKOPT:
            if (*v == ARCH_SOL_SOCKET) {
                *v = 1;
                a[2] = sockopt(a[2]);
            } else if (*v == 1) {
                *v = 0xFFFF;            /* (IPPROTO_ICMP's: none) */
            }
            break;
        case PIPE:                      /* the two descriptors come back in registers: by way of the stack below its end */
            *v = (sp - 64) & ~7u;
            break;
        }
        return;
    }
}

void args_in(struct trapframe *tf)
{
    uint32_t nr = tf->x[2], *a = tf->arg;
    a[0] = tf->x[4];
    a[1] = tf->x[5];
    a[2] = tf->x[6];
    a[3] = tf->orig_a3;
    a[4] = a[5] = a[6] = 0;
    copy_from_user(&a[4], (uint64_t)tf->x[29] + 16, 12);        /* (no stack there: a call that has so many fails by itself) */
    arch_args_in(nr, a, tf->x[29]);
}

uint64_t tf_arg_raw(const struct trapframe *tf, int i)
{
    return i == 3 ? tf->orig_a3 : i < 3 ? tf->x[4 + i] : tf->arg[i];
}

/* ---- and its result ---- */

#define IS_ERR(v) ((v) > (uint32_t)-4096)

void result_out(struct trapframe *tf, uint32_t v)
{
    tf->x[7] = IS_ERR(v);
    tf->x[2] = IS_ERR(v) ? (uint32_t)errno_out((int)-v) : v;
}

uint64_t tf_ret(const struct trapframe *tf)
{
    return (uint64_t)(int64_t)(tf->x[7] ? -errno_in((int)tf->x[2]) : (int32_t)tf->x[2]);
}

void syscall_result(struct trapframe *tf, uint32_t v)
{
    if (!tf_in_syscall(tf))             /* (rt_sigreturn's; exec's new program) */
        return;
    if (!IS_ERR(v) && tf->x[2] == __NR_pipe) {
        uint32_t fd[2];
        if (copy_from_user(fd, tf->arg[0], sizeof fd) == 0) {
            v = fd[0];
            tf->x[3] = fd[1];
        }
    } else if (!IS_ERR(v) && tf->x[2] == __NR_fcntl && tf->x[5] == 3) {         /* F_GETFL */
        v = oflags_out(v);
    }
    result_out(tf, v);
}

/* ---- ioctls ---- */

/* 'T' and what is not made of parts: numbers of its own, whole */
static const struct { uint32_t its, common; } own[] = {
    { 0x6601, FIOCLEX }, { 0x6602, FIONCLEX }, { 0x667D, FIOASYNC }, { 0x667E, FIONBIO }, { 0x467F, FIONREAD },
    { 0x5401, 0x5405 }, { 0x5405, 0x5409 }, { 0x5406, 0x540A }, { 0x5407, TCFLSH }, { 0x5486, 0x5425 },             /* TCSBRK, TCXONC; TCSBRKP */
    { 0x540D, TCGETS }, { 0x540E, TCSETS }, { 0x540F, TCSETSW }, { 0x5410, TCSETSF },
    { 0x740D, 0x540C }, { 0x740E, 0x540D }, { 0x7472, TIOCOUTQ }, { 0x5472, 0x5412 }, { 0x5470, 0x5420 },
    { 0x741D, 0x5415 }, { 0x741B, 0x5416 }, { 0x741C, 0x5417 }, { 0x741A, 0x5418 },             /* TIOCMGET, MBIS, MBIC, MSET */
    { 0x80087467, TIOCSWINSZ }, { 0x40087468, TIOCGWINSZ }, { 0x5471, TIOCNOTTY }, { 0x7401, 0x5423 }, { 0x7400, 0x5424 },
    { 0x80047476, TIOCSPGRP }, { 0x40047477, TIOCGPGRP }, { 0x80047478, 0x541D }, { 0x7416, TIOCGSID },
    { 0x5480, TIOCSCTTY }, { 0x5483, 0x541C }, { 0x5484, 0x541E }, { 0x5485, 0x541F }, { 0x548E, 0x5459 },
    { 0x20005441, TIOCGPTPEER },
    { 0x4030542A, TCGETS2 }, { 0x8030542B, TCSETS2 }, { 0x8030542C, TCSETSW2 }, { 0x8030542D, TCSETSF2 },
};

uint64_t arch_ioctl(uint64_t r)
{
    uint32_t req = (uint32_t)r, dir = req >> 29;
    for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++)
        if (own[i].its == req)
            return own[i].common;
    if (req >= 0x54E0 && req <= 0x54FF) /* (Rainyday's own: tty.c) */
        return req;
    if (!dir)                           /* (one from before they were made of parts) */
        return (req & 0xFF00) == 0x5400 || (req & 0xFF00) == 0x7400 ? 0xFFFFFFFFu : req;
    /* 3 bits of direction (none 1, read 2, write 4) and 13 of size: elsewhere 2 (write 1, read 2) and 14 */
    return (req & 0x1FFFFFFF) | (dir & 2 ? 2u << 30 : 0) | (dir & 4 ? 1u << 30 : 0);
}

/* ---- struct termios: the modes alike but three, the characters in another order, 23 of them ---- */

struct pair { uint32_t its, common; };
static const struct pair lflag[] = {    /* IEXTEN, TOSTOP (and ITOSTOP), ECHOCTL .. EXTPROC */
    { 0x100, 0x8000 }, { 0x8000, 0x100 }, { 0x2000, 0x1000 }, { 0x4000, 0x4000 },
};
/* c_cc: where each of its is elsewhere (0xFF: nowhere) */
static const uint8_t cc[18] = { 0, 1, 2, 3, 6, 5, 16, 7, 8, 9, 10, 0xFF, 12, 13, 14, 15, 4, 11 };

static uint32_t swap(uint32_t v, int in)
{
    uint32_t known = 0, r = 0;
    for (unsigned i = 0; i < sizeof lflag / sizeof lflag[0]; i++) {
        uint32_t from = in ? lflag[i].its : lflag[i].common;
        known |= from;
        if (v & from)
            r |= in ? lflag[i].common : lflag[i].its;
    }
    return r | (v & ~known);
}

void arch_termios_in(struct ktermios *k)
{
    uint8_t c[19];
    memcpy(c, k->c_cc, 19);
    memset(k->c_cc, 0, 19);
    for (unsigned i = 0; i < 18; i++)
        if (cc[i] != 0xFF)
            k->c_cc[cc[i]] = c[i];
    k->c_lflag = swap(k->c_lflag, 1);
}

void arch_termios_out(struct ktermios *k)
{
    uint8_t c[19] = { 0 };
    for (unsigned i = 0; i < 18; i++)
        if (cc[i] != 0xFF)
            c[i] = k->c_cc[cc[i]];
    memcpy(k->c_cc, c, 19);
    k->c_lflag = swap(k->c_lflag, 0);
}
