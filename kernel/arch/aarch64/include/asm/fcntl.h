/* Rainyday aarch64: the open flags Linux numbers its own way on arm64
   (arch/arm64/include/uapi/asm/fcntl.h) */
#ifndef RAINYDAY_ASM_FCNTL_H
#define RAINYDAY_ASM_FCNTL_H

#define O_DIRECTORY  040000
#define O_NOFOLLOW   0100000
#define O_DIRECT     0200000
#define O_LARGEFILE  0400000

#endif
