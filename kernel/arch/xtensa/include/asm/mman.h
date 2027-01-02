/* Rainyday xtensa: mmap(2)'s flags, as Linux numbers them on this arch
   (include/uapi/asm-generic/mman*.h, and arch/xtensa: MIPS-like) */
#ifndef RAINYDAY_ASM_MMAN_H
#define RAINYDAY_ASM_MMAN_H

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_FIXED           0x10
#define MAP_ANONYMOUS       0x800
#define MAP_GROWSDOWN       0x1000       /* (a stack: a fault just below it takes it down) */
#define MAP_HUGETLB         0x80000
#define MAP_FIXED_NOREPLACE 0x100000

#endif
