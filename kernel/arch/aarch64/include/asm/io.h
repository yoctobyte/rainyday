/* Rainyday aarch64: memory-mapped registers (addr from ioremap: Device
   memory), ordered against ordinary memory as Linux's readl and writel are:
   what was stored before a writel is seen by the device's DMA it starts;
   loads after a readl come after it. PCI's I/O ports are a window in
   memory (pci_io; 0: none, reads all ones). */
#ifndef RAINYDAY_ASM_IO_H
#define RAINYDAY_ASM_IO_H

#include <stdint.h>

#define RAINYDAY_MMIO_RW(sfx, type, insn, r)                                     \
    static inline type read##sfx(const volatile void *addr)                   \
    {                                                                          \
        type v;                                                                \
        __asm__ volatile ("ldr" insn " %" r "0, [%1]\n\tdmb oshld"             \
                          : "=r"(v) : "r"(addr) : "memory");                   \
        return v;                                                              \
    }                                                                          \
    static inline void write##sfx(type v, volatile void *addr)                \
    {                                                                          \
        __asm__ volatile ("dmb oshst\n\tstr" insn " %" r "0, [%1]"             \
                          : : "r"(v), "r"(addr) : "memory");                   \
    }
RAINYDAY_MMIO_RW(b, uint8_t, "b", "w")
RAINYDAY_MMIO_RW(w, uint16_t, "h", "w")
RAINYDAY_MMIO_RW(l, uint32_t, "", "w")
RAINYDAY_MMIO_RW(q, uint64_t, "", "x")
#undef RAINYDAY_MMIO_RW

extern volatile uint8_t *pci_io;        /* setup.c */

static inline uint8_t inb(uint16_t port) { return pci_io ? readb(pci_io + port) : 0xFF; }
static inline uint16_t inw(uint16_t port) { return pci_io ? readw(pci_io + port) : 0xFFFF; }
static inline uint32_t inl(uint16_t port) { return pci_io ? readl(pci_io + port) : 0xFFFFFFFFu; }
static inline void outb(uint16_t port, uint8_t v) { if (pci_io) writeb(v, pci_io + port); }
static inline void outw(uint16_t port, uint16_t v) { if (pci_io) writew(v, pci_io + port); }
static inline void outl(uint16_t port, uint32_t v) { if (pci_io) writel(v, pci_io + port); }

static inline void cpu_halt(void)       /* masked, for good */
{
    __asm__ volatile ("msr daifset, #15\n\twfi");
}

#endif
