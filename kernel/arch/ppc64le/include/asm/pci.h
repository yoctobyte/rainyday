/* Rainyday ppc64le: as aarch64's; and the bridge shows the CPU a bus address
   below 4 GiB somewhere else. */
#ifndef RAINYDAY_ASM_PCI_PPC64_H
#define RAINYDAY_ASM_PCI_PPC64_H
#include "../../../aarch64/include/asm/pci.h"
#define ARCH_PCI_OFFSET
extern uint64_t pci_mem_offset;         /* arch/common/pci.c */
#endif
