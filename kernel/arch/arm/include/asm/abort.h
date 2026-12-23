/* Rainyday arm: what a fault status register (IFSR, DFSR) says, LPAE's format. */
#ifndef RAINYDAY_ASM_ABORT_H
#define RAINYDAY_ASM_ABORT_H

#include <stdint.h>

enum { ABORT_OTHER, ABORT_MISSING, ABORT_DENIED, ABORT_ALIGN, ABORT_DEBUG };
#define FSR_WNR (1u << 11)              /* a write */
#define FSR_CM  (1u << 13)              /* cache maintenance: says "write", is not */

static inline int abort_kind(uint32_t fsr)
{
    uint32_t c = fsr & 0x3F;
    return c == 0x21 ? ABORT_ALIGN : c == 0x22 ? ABORT_DEBUG : (c & 0x3C) == 0x0C ? ABORT_DENIED :
           (c & 0x3C) == 0x04 || (c & 0x3C) == 0x08 ? ABORT_MISSING : ABORT_OTHER;      /* (translation, access flag) */
}

#endif
