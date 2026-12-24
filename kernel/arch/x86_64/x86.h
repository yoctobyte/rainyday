/* Rainyday x86-64: control registers, MSRs, TLB. */
#ifndef RAINYDAY_ARCH_X86_64_X86_H
#define RAINYDAY_ARCH_X86_64_X86_H

#include <stdint.h>
#include "asm/atomic.h"
#include "asm/cpu.h"

/* (arch/i686 has this file too: its control registers are 32 bits) */
#ifdef __i386__
typedef uint32_t crword;
#define MOVCR "movl"
#define FX64  ""
#else
typedef uint64_t crword;
#define MOVCR "movq"
#define FX64  "64"
#endif

#define MSR_EFER        0xC0000080
#define MSR_STAR        0xC0000081
#define MSR_LSTAR       0xC0000082
#define MSR_CSTAR       0xC0000083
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
    crword v;
    __asm__ volatile (MOVCR " %%cr2, %0" : "=r"(v));
    return v;
}

static inline uint64_t read_cr0(void)
{
    crword v;
    __asm__ volatile (MOVCR " %%cr0, %0" : "=r"(v));
    return v;
}

static inline void write_cr0(uint64_t v)
{
    __asm__ volatile (MOVCR " %0, %%cr0" : : "r"((crword)v) : "memory");
}

static inline uint64_t read_cr3(void)
{
    crword v;
    __asm__ volatile (MOVCR " %%cr3, %0" : "=r"(v));
    return v;
}

static inline void write_cr3(uint64_t v)
{
    __asm__ volatile (MOVCR " %0, %%cr3" : : "r"((crword)v) : "memory");
}

static inline void fxsave(void *area)        /* 512 bytes, 16-aligned */
{
    __asm__ volatile ("fxsave" FX64 " (%0)" : : "r"(area) : "memory");
}

static inline void fxrstor(const void *area)
{
    __asm__ volatile ("fxrstor" FX64 " (%0)" : : "r"(area) : "memory");
}

static inline void xsave(void *area, uint64_t features)      /* 64-aligned */
{
    __asm__ volatile ("xsave" FX64 " (%0)" : : "r"(area), "a"((uint32_t)features),
                      "d"((uint32_t)(features >> 32)) : "memory");
}

static inline void xrstor(const void *area, uint64_t features)
{
    __asm__ volatile ("xrstor" FX64 " (%0)" : : "r"(area), "a"((uint32_t)features),
                      "d"((uint32_t)(features >> 32)) : "memory");
}

static inline void xsetbv(uint32_t which, uint64_t value)
{
    __asm__ volatile ("xsetbv" : : "c"(which), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static inline void write_cr4(uint64_t v)
{
    __asm__ volatile (MOVCR " %0, %%cr4" : : "r"((crword)v) : "memory");
}

static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])  /* eax, ebx, ecx, edx */
{
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

/* the x87/SSE state a fresh program starts with */
static inline void fpu_reset(void)
{
    uint32_t mxcsr = 0x1F80;
#ifdef __i386__
    uint32_t r[4];
    cpuid(1, 0, r);
    if (!(r[3] & (1u << 25))) {         /* (a Pentium II: no SSE) */
        __asm__ volatile ("fninit");
        return;
    }
#endif
    __asm__ volatile ("fninit\n\tldmxcsr %0" : : "m"(mxcsr));
}

extern int nx_supported;                /* vm.c */
void vm_detect_nx(void);

static inline uint64_t read_cr4(void)
{
    crword v;
    __asm__ volatile (MOVCR " %%cr4, %0" : "=r"(v));
    return v;
}

static inline uint64_t xgetbv(uint32_t which)  /* only with CR4.OSXSAVE */
{
    uint32_t lo, hi;
    __asm__ volatile ("xgetbv" : "=a"(lo), "=d"(hi) : "c"(which));
    return ((uint64_t)hi << 32) | lo;
}

const char *cpu_vulnerability(const char *name);        /* cpuinfo.c */
const char *cpu_mitigation(const char *name);   /* cpu.c, for cpuinfo.c's cpu_vulnerability */
extern int cpu_ibpb_on;                         /* cpu.c: IBPB used (0163: Spectre v2) */
void cpu_ibpb(void);                            /* the branch predictors emptied (when cpu_ibpb_on) */
struct proc;
void cpu_ibpb_switch(const struct proc *p);     /* at a switch to p: IBPB if another user's process ran here */
extern const int kernel_retpolines;             /* retpoline.S (gcc's build: 1) or noretpoline.c (pxx's: 0) */
void cpu_rsb_fill(void);                        /* the return stack buffer refilled (retpoline.S) */

#endif
