/* Gibux x86-64: control registers, MSRs, TLB. */
#ifndef GIBUX_ARCH_X86_64_X86_H
#define GIBUX_ARCH_X86_64_X86_H

#include <stdint.h>

#define MSR_EFER        0xC0000080
#define MSR_STAR        0xC0000081
#define MSR_LSTAR       0xC0000082
#define MSR_FMASK       0xC0000084
#define MSR_FS_BASE     0xC0000100
#define MSR_GS_BASE     0xC0000101

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static inline uint64_t read_cr2(void)
{
    uint64_t v;
    __asm__ volatile ("movq %%cr2, %0" : "=r"(v));
    return v;
}

/* *p = nv if it is old, atomically against every CPU; returns what *p was */
static inline uint32_t cmpxchg32(volatile uint32_t *p, uint32_t old, uint32_t nv)
{
    uint32_t prev;
    __asm__ volatile ("lock cmpxchgl %2, (%1)" : "=a"(prev) : "r"(p), "r"(nv), "0"(old) : "memory");
    return prev;
}

static inline uint64_t read_cr0(void)
{
    uint64_t v;
    __asm__ volatile ("movq %%cr0, %0" : "=r"(v));
    return v;
}

static inline uint64_t read_cr3(void)
{
    uint64_t v;
    __asm__ volatile ("movq %%cr3, %0" : "=r"(v));
    return v;
}

static inline void write_cr3(uint64_t v)
{
    __asm__ volatile ("movq %0, %%cr3" : : "r"(v) : "memory");
}

static inline void fxsave(void *area)        /* 512 bytes, 16-aligned */
{
    __asm__ volatile ("fxsave64 (%0)" : : "r"(area) : "memory");
}

static inline void fxrstor(const void *area)
{
    __asm__ volatile ("fxrstor64 (%0)" : : "r"(area) : "memory");
}

static inline void xsave(void *area, uint64_t features)      /* 64-aligned */
{
    __asm__ volatile ("xsave64 (%0)" : : "r"(area), "a"((uint32_t)features),
                      "d"((uint32_t)(features >> 32)) : "memory");
}

static inline void xrstor(const void *area, uint64_t features)
{
    __asm__ volatile ("xrstor64 (%0)" : : "r"(area), "a"((uint32_t)features),
                      "d"((uint32_t)(features >> 32)) : "memory");
}

static inline void xsetbv(uint32_t which, uint64_t value)
{
    __asm__ volatile ("xsetbv" : : "c"(which), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static inline void write_cr4(uint64_t v)
{
    __asm__ volatile ("movq %0, %%cr4" : : "r"(v) : "memory");
}

/* the x87/SSE state a fresh program starts with */
static inline void fpu_reset(void)
{
    uint32_t mxcsr = 0x1F80;
    __asm__ volatile ("fninit\n\tldmxcsr %0" : : "m"(mxcsr));
}

static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])  /* eax, ebx, ecx, edx */
{
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

static inline uint64_t read_cr4(void)
{
    uint64_t v;
    __asm__ volatile ("movq %%cr4, %0" : "=r"(v));
    return v;
}

static inline uint64_t xgetbv(uint32_t which)  /* only with CR4.OSXSAVE */
{
    uint32_t lo, hi;
    __asm__ volatile ("xgetbv" : "=a"(lo), "=d"(hi) : "c"(which));
    return ((uint64_t)hi << 32) | lo;
}

static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    __asm__ volatile ("sti\n\thlt\n\tcli" : : : "memory");
}

#endif
