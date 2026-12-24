/* Rainyday mips: struct stat64 and struct statfs of the 32-bit ABI (its uapi
   asm/stat.h, asm/statfs.h), for syscall.c */
#ifndef RAINYDAY_ASM_STAT64_H
#define RAINYDAY_ASM_STAT64_H

#include <stdint.h>

struct stat64_k {
    uint32_t dev, pad0[3];
    uint64_t ino;
    uint32_t mode, nlink, uid, gid;
    uint32_t rdev, pad1[3];
    int64_t size;
    uint32_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    uint32_t blksize, pad2;
    uint64_t blocks;
};
_Static_assert(sizeof(struct stat64_k) == 104, "stat64");
#endif
