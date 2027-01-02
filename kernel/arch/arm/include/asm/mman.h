/* Rainyday arm: as aarch64's (mmap(2)'s flags) */
#include "../../../aarch64/include/asm/mman.h"
#define ARCH_SHMLBA         0x4000      /* where shmat may map: its multiples (Linux's, for the old caches: four pages) */
