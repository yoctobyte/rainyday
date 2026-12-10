/* Rainyday x86-64: the CPU operations the portable code uses. */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>

/* crc32c by the CPU's crc32 (SSE4.2): cpu_crc32c says it has it (cpu.c) */
extern int cpu_crc32c;
uint32_t crc32c_hw(uint32_t crc, const void *p, size_t n);
static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    if (!cpu_crc32c)
        return 0;
    *crc = crc32c_hw(*crc, p, n);
    return 1;
}

void cpu_idle_wait(void);       /* cpu.c: hlt, or MWAIT into a deeper C-state */
static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    cpu_idle_wait();
}

/* in a busy-wait loop: tell the CPU (and keep the compiler re-reading) */
static inline void cpu_relax(void)
{
    __asm__ volatile ("pause" : : : "memory");
}

/* A thread's TLS pointers: x86-64 keeps them in the FS and GS base
   registers (MSRs 0xC0000100 and 0xC0000101). */
static inline uint64_t cpu_fs_base(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000100u));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t cpu_gs_base(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000101u));
    return ((uint64_t)hi << 32) | lo;
}

static inline void cpu_set_fs_base(uint64_t v)
{
    __asm__ volatile ("wrmsr" : : "c"(0xC0000100u), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static inline void cpu_set_gs_base(uint64_t v)
{
    __asm__ volatile ("wrmsr" : : "c"(0xC0000101u), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

#endif
