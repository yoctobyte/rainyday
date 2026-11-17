/* Gibux Xtensa: memory-mapped registers. The ESP32-S3's peripherals take
   32-bit accesses only; MEMW keeps the order of device accesses. */
#ifndef GIBUX_ASM_IO_H
#define GIBUX_ASM_IO_H

#include <stdint.h>

static inline uint32_t readl(const volatile void *addr)
{
    __asm__ volatile ("memw" : : : "memory");
    return *(const volatile uint32_t *)addr;
}

static inline void writel(uint32_t v, volatile void *addr)
{
    __asm__ volatile ("memw" : : : "memory");
    *(volatile uint32_t *)addr = v;
}

/* a register by its bus address */
#define REG(a) ((volatile void *)(unsigned long)(a))

static inline void cpu_halt(void)       /* masked, for good */
{
    for (;;)
        __asm__ volatile ("rsil a2, 15\n\twaiti 15" : : : "a2", "memory");
}

#endif
