/* Rainyday armv6: which of a Raspberry Pi's own devices go to driver
   processes (dev/vfio_platform.c; bcm2835.c) */
#ifndef RAINYDAY_ASM_VFIO_PLATFORM_H
#define RAINYDAY_ASM_VFIO_PLATFORM_H

#include <stdint.h>

/* their device tree names, and the name a driver is told */
#define ARCH_VFIO_PLATFORM { "brcm,bcm2835-usb", "brcm,bcm2835-usb" }, { "brcm,bcm2708-usb", "brcm,bcm2835-usb" }
int arch_vfio_platform_on(const char *name);        /* powered; -1: it cannot be */
void arch_dma_uncached(uint64_t pa, uint64_t n);    /* RAM used uncached from now on: nothing of it left in the cache */

#endif
