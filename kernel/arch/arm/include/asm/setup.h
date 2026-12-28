/* Rainyday arm: as aarch64's (what kmain asks of the arch) */
#if __ARM_ARCH >= 7
#define ARCH_NO_KTEST                   /* (none of its own) */
#endif
#include "../../../aarch64/include/asm/setup.h"
