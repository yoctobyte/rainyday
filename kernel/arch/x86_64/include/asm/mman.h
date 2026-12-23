/* Rainyday x86_64: mmap(2)'s flags, as Linux numbers them on this arch
   (include/uapi/asm-generic/mman*.h) */
#ifndef RAINYDAY_ASM_MMAN_H
#define RAINYDAY_ASM_MMAN_H

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_FIXED           0x10
#define MAP_ANONYMOUS       0x20
#define MAP_HUGETLB         0x40000
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_32BIT           0x40        /* x86-64 only: in the first 2 GiB (1..2 GiB, as Linux) */

#endif
