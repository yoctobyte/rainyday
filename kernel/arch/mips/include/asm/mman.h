/* Rainyday mips: mmap(2)'s flags, as Linux numbers them on this arch */
#ifndef RAINYDAY_ASM_MMAN_H
#define RAINYDAY_ASM_MMAN_H

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_FIXED           0x10
#define MAP_ANONYMOUS       0x800
#define MAP_GROWSDOWN       0x1000       /* (a stack: a fault just below it takes it down) */
#define MAP_HUGETLB         0x80000
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_LOCKED          0x8000
/* what MAP_SHARED_VALIDATE (3) knows (aarch64's says more) */
#define MAP_KNOWN           (0x03 | 0x10 | 0x400 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x8000 | 0x10000 | 0x20000 | \
                             0x40000 | 0x80000 | 0x100000 | 0x4000000 | 0xFC000000u)
#define ARCH_SHMLBA         0x40000     /* where shmat may map: its multiples (Linux's: more than any cache asks) */

#endif
