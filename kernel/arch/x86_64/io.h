/* Gibux x86-64: port I/O and CPU control. */
#ifndef GIBUX_ARCH_X86_64_IO_H
#define GIBUX_ARCH_X86_64_IO_H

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

static inline void cpu_halt(void)
{
    __asm__ volatile ("cli; hlt");
}

#endif
