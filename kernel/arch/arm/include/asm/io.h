/* Rainyday arm: memory-mapped registers, as aarch64's: ordered against
   ordinary memory as Linux's readl and writel are. A 64-bit register is
   read and written as two of 32, the low one first (no device here needs it
   at once). PCI's I/O ports are a window in memory (pci_io; 0: none, reads
   all ones). */
#ifndef RAINYDAY_ASM_IO_H
#define RAINYDAY_ASM_IO_H

#include <stdint.h>
#include "asm/barrier.h"

#define RAINYDAY_MMIO_RW(sfx, type, insn)                                        \
    static inline type read##sfx(const volatile void *addr)                   \
    {                                                                          \
        uint32_t v;                                                            \
        __asm__ volatile ("ldr" insn " %0, [%1]"                                 \
                          : "=r"(v) : "r"(addr) : "memory");                   \
        dma_rmb();                                                             \
        return (type)v;                                                        \
    }                                                                          \
    static inline void write##sfx(type v, volatile void *addr)                \
    {                                                                          \
        dma_wmb();                                                             \
        __asm__ volatile ("str" insn " %0, [%1]"                               \
                          : : "r"((uint32_t)v), "r"(addr) : "memory");         \
    }
RAINYDAY_MMIO_RW(b, uint8_t, "b")
RAINYDAY_MMIO_RW(w, uint16_t, "h")
RAINYDAY_MMIO_RW(l, uint32_t, "")
#undef RAINYDAY_MMIO_RW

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
    __asm__ volatile ("cpsid aif");
    cpu_wait();
}

#endif
