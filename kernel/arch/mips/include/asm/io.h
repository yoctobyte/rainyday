/* Rainyday mips: memory-mapped registers (addr from ioremap), ordered against
   ordinary memory as Linux's readl and writel are. Devices' registers are
   little-endian, the CPU here big-endian: a value of more than a byte is
   turned round. PCI's I/O ports are a window in memory (pci_io; 0: none,
   reads all ones). */
#ifndef RAINYDAY_ASM_IO_H
#define RAINYDAY_ASM_IO_H

#include <stdint.h>
#include "../../../../endian.h"

#define RAINYDAY_MMIO_RW(sfx, type, turn)                                      \
    static inline type read##sfx(const volatile void *addr)                    \
    {                                                                          \
        type v = *(const volatile type *)addr;                                 \
        __asm__ volatile ("sync" : : : "memory");                              \
        return turn(v);                                                        \
    }                                                                          \
    static inline void write##sfx(type v, volatile void *addr)                 \
    {                                                                          \
        __asm__ volatile ("sync" : : : "memory");                              \
        *(volatile type *)addr = turn(v);                                      \
    }
RAINYDAY_MMIO_RW(b, uint8_t, )
RAINYDAY_MMIO_RW(w, uint16_t, to_le16)
RAINYDAY_MMIO_RW(l, uint32_t, to_le32)
#undef RAINYDAY_MMIO_RW

/* (two halves, the lower first: the CPU has no 64-bit access) */
static inline uint64_t readq(const volatile void *addr)
{
    uint32_t lo = readl(addr);
    return lo | (uint64_t)readl((const volatile uint8_t *)addr + 4) << 32;
}
static inline void writeq(uint64_t v, volatile void *addr)
{
    writel((uint32_t)v, addr);
    writel((uint32_t)(v >> 32), (volatile uint8_t *)addr + 4);
}

extern volatile uint8_t *pci_io;        /* setup.c */

static inline uint8_t inb(uint16_t port) { return pci_io ? readb(pci_io + port) : 0xFF; }
static inline uint16_t inw(uint16_t port) { return pci_io ? readw(pci_io + port) : 0xFFFF; }
static inline uint32_t inl(uint16_t port) { return pci_io ? readl(pci_io + port) : 0xFFFFFFFFu; }
static inline void outb(uint16_t port, uint8_t v) { if (pci_io) writeb(v, pci_io + port); }
static inline void outw(uint16_t port, uint16_t v) { if (pci_io) writew(v, pci_io + port); }
static inline void outl(uint16_t port, uint32_t v) { if (pci_io) writel(v, pci_io + port); }

static inline void cpu_halt(void)       /* masked, for good */
{
    __asm__ volatile ("wait");
}

#endif
