/* Rainyday x86-64: device registers: port I/O, and memory-mapped registers
   (readl/writel and the like, as Linux names them). On x86 an uncached
   mapping orders these accesses already; other arches add barriers
   here. */
#ifndef RAINYDAY_ASM_IO_H
#define RAINYDAY_ASM_IO_H

#define ARCH_HAS_PORTS                  /* I/O ports are the CPU's own, not a window in memory */

#include <stdint.h>

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outw(uint16_t port, uint16_t v)
{
    __asm__ volatile ("outw %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile ("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outl(uint16_t port, uint32_t v)
{
    __asm__ volatile ("outl %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

/* memory-mapped registers (addr from ioremap) */
#define RAINYDAY_MMIO_RW(sfx, type)                                              \
    static inline type read##sfx(const volatile void *addr)                   \
    {                                                                          \
        type v = *(const volatile type *)addr;                                \
        __asm__ volatile ("" : : : "memory");                                 \
        return v;                                                              \
    }                                                                          \
    static inline void write##sfx(type v, volatile void *addr)                \
    {                                                                          \
        __asm__ volatile ("" : : : "memory");                                 \
        *(volatile type *)addr = v;                                           \
    }
RAINYDAY_MMIO_RW(b, uint8_t)
RAINYDAY_MMIO_RW(w, uint16_t)
RAINYDAY_MMIO_RW(l, uint32_t)
RAINYDAY_MMIO_RW(q, uint64_t)
#undef RAINYDAY_MMIO_RW

static inline void cpu_halt(void)
{
    __asm__ volatile ("cli; hlt");
}

#endif
