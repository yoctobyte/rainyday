/* Rainyday mips: instructions the CPU traps on and the kernel does: a load or
   store at an address that is not a multiple of its size (Linux does these
   too, and the network's headers lie so in the kernel's own buffers), and
   RDHWR of the TLS pointer where the CPU has no register for it. The
   floating-point ones: fpemu.c. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "mips.h"

static int get(const struct trapframe *tf, uint32_t at, void *to, uint32_t n)
{
    if (tf_user(tf))
        return at < USER_TOP ? (int)copy_from_user(to, at, n) : -1;
    if (at < USER_TOP)                  /* (a user copy's: asm/uaccess.S has only aligned ones) */
        return -1;
    const uint8_t *b = (const uint8_t *)(unsigned long)at;
    for (uint32_t i = 0; i < n; i++)
        ((uint8_t *)to)[i] = b[i];
    return 0;
}

static int put(const struct trapframe *tf, uint32_t at, const void *from, uint32_t n)
{
    if (tf_user(tf))
        return at < USER_TOP ? (int)copy_to_user(at, from, n) : -1;
    if (at < USER_TOP)
        return -1;
    volatile uint8_t *b = (volatile uint8_t *)(unsigned long)at;
    for (uint32_t i = 0; i < n; i++)
        b[i] = ((const uint8_t *)from)[i];
    return 0;
}

/* past the instruction at at; w: the branch, when that is its delay slot */
int insn_next(struct trapframe *tf, int slot, uint32_t w)
{
    uint32_t pc = tf->pc, *x = tf->x, s = x[w >> 21 & 31], t = x[w >> 16 & 31];
    if (!slot) {
        tf->pc = pc + 4;
        return 0;
    }
    uint32_t to = pc + 4 + ((uint32_t)(int32_t)(int16_t)w << 2);
    int go;
    switch (w >> 26) {
    case 0:                             /* JR, JALR (it wrote its link itself) */
        if ((w & 0x3E) != 8)
            return -1;
        tf->pc = s;
        return 0;
    case 1:                             /* BLTZ, BGEZ and their kin */
        go = w >> 16 & 1 ? (int32_t)s >= 0 : (int32_t)s < 0;
        break;
    case 2: case 3:                     /* J, JAL */
        tf->pc = ((pc + 4) & 0xF0000000u) | (w & 0x3FFFFFF) << 2;
        return 0;
    case 4: case 20: go = s == t; break;
    case 5: case 21: go = s != t; break;
    case 6: case 22: go = (int32_t)s <= 0; break;
    case 7: case 23: go = (int32_t)s > 0; break;
    case 17:                            /* BC1F, BC1T: by the FPU's condition */
        if ((w >> 21 & 31) != 8 || !tf_user(tf))
            return -1;
        arch_thread_sync(current);
        go = (current->arch.fp->fcsr >> (w >> 18 & 7 ? 24 + (w >> 18 & 7) : 23) & 1) == (w >> 16 & 1);
        break;
    default: return -1;
    }
    tf->pc = go ? to : pc + 8;
    return 0;
}

int insn_emulate(struct trapframe *tf)
{
    if (tf_user(tf) && ((tf->vector == EXC_NO_CP && (tf->cause >> 28 & 3) == 1 && !fpu_there) ||
                        (tf->vector == EXC_FP && current->arch.fp->fcsr >> 17 & 1)))
        return fp_emulate(tf);          /* (trap() has saved the registers for the second) */
    uint32_t slot = tf->cause & CAUSE_BD ? 4 : 0, w, branch = 0, v;
    if ((tf->pc & 3) || get(tf, tf->pc + slot, &w, 4) || (slot && get(tf, tf->pc, &branch, 4)))
        return 0;
    uint32_t op = w >> 26, rt = w >> 16 & 31, at = tf->x[w >> 21 & 31] + (uint32_t)(int32_t)(int16_t)w;
    if (tf->vector == EXC_NO_INSN) {
        if ((w & 0xFFE0FFFF) != 0x7C00E83B || !tf_user(tf))     /* rdhwr rt, $29 */
            return 0;
        if (insn_next(tf, slot != 0, branch) < 0)    /* (the registers as the branch read them) */
            return 0;
        tf->x[rt] = current->arch.tls;
        tf->x[0] = 0;
        return 1;
    }
    struct trapframe was = *tf;
    if (insn_next(tf, slot != 0, branch) < 0)
        return 0;
    uint16_t h;
    int bad = 0;
    switch (op) {
    case 0x21: case 0x25:               /* LH, LHU */
        if (!(bad = get(&was, at, &h, 2)))
            tf->x[rt] = op == 0x21 ? (uint32_t)(int32_t)(int16_t)h : h;
        break;
    case 0x23:                          /* LW */
        if (!(bad = get(&was, at, &v, 4)))
            tf->x[rt] = v;
        break;
    case 0x29:                          /* SH */
        h = (uint16_t)was.x[rt];
        bad = put(&was, at, &h, 2);
        break;
    case 0x2B:                          /* SW */
        bad = put(&was, at, &was.x[rt], 4);
        break;
    case 0x13: case 0x31: case 0x35: case 0x39: case 0x3D:      /* the FPU's loads and stores */
        *tf = was;
        return tf_user(tf) ? fp_emulate(tf) : 0;
    default:
        *tf = was;
        return 0;
    }
    if (bad) {
        *tf = was;
        return -1;
    }
    tf->x[0] = 0;
    return 1;
}
