/* Rainyday x86_64: mmap(2)'s flags, as Linux numbers them on this arch
   (include/uapi/asm-generic/mman*.h) */
#ifndef RAINYDAY_ASM_MMAN_H
#define RAINYDAY_ASM_MMAN_H

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_FIXED           0x10
#define MAP_ANONYMOUS       0x20
#define MAP_GROWSDOWN       0x100       /* (a stack: a fault just below it takes it down) */
#define MAP_HUGETLB         0x40000
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_LOCKED          0x2000
/* what MAP_SHARED_VALIDATE (3) knows; another flag with it is EOPNOTSUPP
   (Linux's LEGACY_MAP_MASK and the huge page size bits; MAP_SYNC left out:
   no DAX file here, so EOPNOTSUPP too, as Linux for one not DAX) */
#define MAP_KNOWN           (0x03 | 0x10 | 0x20 | 0x100 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x8000 | \
                             0x10000 | 0x20000 | 0x40000 | 0x100000 | 0x4000000 | 0xFC000000u | 0x40)
#define MAP_32BIT           0x40        /* x86-64 only: in the first 2 GiB (1..2 GiB, as Linux) */

#endif
