/* Rainyday s390x: there are no registers in memory and no ports: devices are
   behind channels (css.c). These are for the drivers of other machines,
   which find nothing here; little-endian values, as they expect. */
#ifndef RAINYDAY_ASM_IO_H
#define RAINYDAY_ASM_IO_H

#include <stdint.h>

static inline uint8_t readb(const volatile void *a) { return *(const volatile uint8_t *)a; }
static inline uint16_t readw(const volatile void *a) { return __builtin_bswap16(*(const volatile uint16_t *)a); }
static inline uint32_t readl(const volatile void *a) { return __builtin_bswap32(*(const volatile uint32_t *)a); }
static inline uint64_t readq(const volatile void *a) { return __builtin_bswap64(*(const volatile uint64_t *)a); }
static inline void writeb(uint8_t v, volatile void *a) { *(volatile uint8_t *)a = v; }
static inline void writew(uint16_t v, volatile void *a) { *(volatile uint16_t *)a = __builtin_bswap16(v); }
static inline void writel(uint32_t v, volatile void *a) { *(volatile uint32_t *)a = __builtin_bswap32(v); }
static inline void writeq(uint64_t v, volatile void *a) { *(volatile uint64_t *)a = __builtin_bswap64(v); }

static inline uint8_t inb(uint16_t port) { (void)port; return 0xFF; }
static inline uint16_t inw(uint16_t port) { (void)port; return 0xFFFF; }
static inline uint32_t inl(uint16_t port) { (void)port; return 0xFFFFFFFFu; }
static inline void outb(uint16_t port, uint8_t v) { (void)port; (void)v; }
static inline void outw(uint16_t port, uint16_t v) { (void)port; (void)v; }
static inline void outl(uint16_t port, uint32_t v) { (void)port; (void)v; }

void cpu_halt(void);                    /* masked, for good (entry.S) */

#endif
