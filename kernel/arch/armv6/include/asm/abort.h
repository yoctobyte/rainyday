/* Rainyday armv6: what a fault status register (IFSR, DFSR) says, short
   descriptors' format (bit 10 and bits 3:0). */
#ifndef RAINYDAY_ASM_ABORT_H
#define RAINYDAY_ASM_ABORT_H

#include <stdint.h>

enum { ABORT_OTHER, ABORT_MISSING, ABORT_DENIED, ABORT_ALIGN, ABORT_DEBUG };
#define FSR_WNR (1u << 11)              /* a write */
#define FSR_CM  (1u << 13)              /* (never set here) */

static inline int abort_kind(uint32_t fsr)
{
    switch (fsr & 0x40F) {
    case 0x1: return ABORT_ALIGN;
    case 0x2: return ABORT_DEBUG;
    case 0x3: case 0x5: case 0x6: case 0x7: return ABORT_MISSING;       /* translation, access flag */
    case 0x9: case 0xB: case 0xD: case 0xF: return ABORT_DENIED;        /* domain, permission */
    }
    return ABORT_OTHER;
}

#endif
