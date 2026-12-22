/* Rainyday ppc64le: the tty and file ioctls' numbers inside the kernel: asm-generic's; a program's are made into them, asm/abi.h,
   on the way in */
#ifndef RAINYDAY_ASM_IOCTLS_H
#define RAINYDAY_ASM_IOCTLS_H

#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TCFLSH      0x540B
#define TIOCSCTTY   0x540E
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCOUTQ    0x5411
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define FIONREAD    0x541B
#define FIONBIO     0x5421
#define FIOASYNC    0x5452
#define TIOCNOTTY   0x5422
#define TIOCGSID    0x5429
#define TCGETS2     0x802C542A          /* termios2: struct ktermios and two speeds */
#define TCSETS2     0x402C542B
#define TCSETSW2    0x402C542C
#define TCSETSF2    0x402C542D
#define TIOCGPTN    0x80045430
#define TIOCSPTLCK  0x40045431
#define TIOCGPTPEER 0x5441
#define FIONCLEX    0x5450
#define FIOCLEX     0x5451

#endif
