/* Rainyday x86-64: the FPU, SSE and AVX state. Where the CPU has XSAVE, the
 * kernel turns it on (CR4.OSXSAVE) with the x87, SSE and AVX state in
 * XCR0, and AVX-512's three parts when the CPU has them all; a process's
 * state is then saved and restored whole with XSAVE and XRSTOR, so
 * programs may use AVX as on Linux. Without XSAVE, FXSAVE's x87 and SSE.
 */
#include <stdint.h>
#include "asm/fpu.h"
#include "x86.h"
#include "../../kmalloc.h"
#include "../../panic.h"
#include "../../lib/string.h"

#define CR4_OSXSAVE (1UL << 18)

uint32_t fpu_size = 512;
uint64_t fpu_xfeatures;
uint32_t fpu_mxcsr_mask = 0xFFBF;
uint8_t *fpu_clean;

void fpu_init(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    if (r[2] & (1u << 26)) {            /* XSAVE */
        cpuid(0xD, 0, r);
        uint64_t has = r[0] | (uint64_t)r[3] << 32;
        uint64_t want = has & 3;        /* x87, SSE */
        if (has & 4) {
            want |= 4;                  /* AVX */
            if ((has & 0xE0) == 0xE0)
                want |= 0xE0;           /* AVX-512: opmask, ZMM_Hi256, Hi16_ZMM */
        }
        write_cr4(read_cr4() | CR4_OSXSAVE);
        xsetbv(0, want);
        cpuid(0xD, 0, r);
        fpu_size = r[1];                /* for the features now on */
        fpu_xfeatures = want;
    }
    uint8_t *raw = kmalloc(fpu_size + 64);
    if (!raw)
        panic("fpu: out of memory");
    fpu_clean = (uint8_t *)(((uintptr_t)raw + 63) & ~63UL);
    memset(fpu_clean, 0, fpu_size);
    /* the MXCSR bits the CPU allows, from FXSAVE's image */
    fpu_reset();
    fxsave(fpu_clean);
    uint32_t mask;
    memcpy(&mask, fpu_clean + 28, 4);
    if (mask)
        fpu_mxcsr_mask = mask;
    if (fpu_xfeatures) {
        /* x87's control word and MXCSR as after FNINIT; a header saying
           every part is in its first state */
        memset(fpu_clean, 0, fpu_size);
        uint16_t fcw = 0x037F;
        uint32_t mxcsr = 0x1F80;
        memcpy(fpu_clean, &fcw, 2);
        memcpy(fpu_clean + 24, &mxcsr, 4);
    }
    fpu_restore(fpu_clean);
}

void fpu_save(void *area)
{
    if (fpu_xfeatures)
        xsave(area, fpu_xfeatures);
    else
        fxsave(area);
}

void fpu_restore(const void *area)
{
    if (fpu_xfeatures)
        xrstor(area, fpu_xfeatures);
    else
        fxrstor(area);
}

void fpu_sanitize(uint8_t *area)
{
    uint32_t mxcsr;
    memcpy(&mxcsr, area + 24, 4);
    mxcsr &= fpu_mxcsr_mask;
    memcpy(area + 24, &mxcsr, 4);
    if (fpu_xfeatures) {
        uint64_t bv;
        memcpy(&bv, area + 512, 8);
        bv &= fpu_xfeatures;
        memset(area + 512, 0, 64);      /* XCOMP_BV and the reserved bytes: 0 */
        memcpy(area + 512, &bv, 8);
    }
}
