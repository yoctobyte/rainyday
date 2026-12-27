/* Rainyday armv6 (ARM1176: a Raspberry Pi 1 or Zero): arm's address space. */
#ifndef ARCH_MACHINE
#define ARCH_MACHINE "armv6l"
#define ARCH_PLATFORM "v6l"
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_BOOT_FB                         /* the firmware is asked for a screen: arch_boot_fb (bootfb.c) */
#endif
#include "../../../arm/include/asm/layout.h"
