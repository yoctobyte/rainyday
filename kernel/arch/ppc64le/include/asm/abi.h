/* Rainyday ppc64le: where powerpc's programs number things unlike everybody
   else's: made into the common numbers on the way in, and back. */
#ifndef RAINYDAY_ASM_ABI_H
#define RAINYDAY_ASM_ABI_H

#include <stdint.h>

struct ktermios;
uint64_t arch_ioctl(uint64_t req);      /* an ioctl's number (abi.c) */
void arch_termios_in(struct ktermios *k);       /* a program's struct termios, 44 bytes with its speeds, in place */
void arch_termios_out(struct ktermios *k);

/* SOL_SOCKET's options 16 to 21 */
static inline int arch_sockopt(int level, int opt)
{
    static const uint8_t common[6] = { 18, 19, 20, 21, 16, 17 };
    return level == 1 && opt >= 16 && opt <= 21 ? common[opt - 16] : opt;
}

#endif
