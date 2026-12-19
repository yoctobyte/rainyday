/* Rainyday Xtensa: the tty and file ioctls' numbers, as Linux has them on
   this arch (arch/xtensa/include/uapi/asm/ioctls.h: the termios ones as
   i386, many others _IOR/_IOW-encoded, the generic encoding) */
#ifndef RAINYDAY_ASM_IOCTLS_H
#define RAINYDAY_ASM_IOCTLS_H

#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TCFLSH      0x741F              /* _IO('t', 31) */
#define TIOCSCTTY   0x540E              /* _IO('T', 14) */
#define TIOCGPGRP   0x80047477          /* _IOR('t', 119, int) */
#define TIOCSPGRP   0x40047476          /* _IOW('t', 118, int) */
#define TIOCOUTQ    0x80047473          /* _IOR('t', 115, int) */
#define TIOCGWINSZ  0x80087468          /* _IOR('t', 104, struct winsize) */
#define TIOCSWINSZ  0x40087467          /* _IOW('t', 103, struct winsize) */
#define FIONREAD    0x8004667F          /* _IOR('f', 127, int) */
#define FIONBIO     0x4004667E          /* _IOW('f', 126, int) */
#define FIOASYNC    0x4004667D          /* _IOW('f', 125, int) */
#define TIOCNOTTY   0x5422              /* _IO('T', 34) */
#define TIOCGSID    0x80045429          /* _IOR('T', 41, pid_t) */
#define TCGETS2     0x802C542A          /* _IOR('T', 42, struct termios2) */
#define TCSETS2     0x402C542B
#define TCSETSW2    0x402C542C
#define TCSETSF2    0x402C542D
#define TIOCGPTN    0x80045430
#define TIOCSPTLCK  0x40045431
#define TIOCGPTPEER 0x5441
#define FIOCLEX     0x6601              /* _IO('f', 1) */
#define FIONCLEX    0x6602              /* _IO('f', 2) */

#endif
