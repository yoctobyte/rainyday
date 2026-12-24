/* Rainyday mips: a program's floating-point instructions done by the kernel:
   all of them on a CPU without an FPU (most routers'; or with "nofpu" on the
   command line), and one an FPU leaves to the system ("unimplemented": a very
   small number, on real CPUs). The registers are struct fpstate's, the
   arithmetic arch/common/softfp.c's. MIPS32 release 2 with 16 registers of 64
   bits (Status.FR = 0), NaNs as before 2008 unless the FPU says the newer; no paired singles, no 64-bit
   whole numbers (FR = 1 only).
     A branch on a condition takes the instruction behind it along: that one
   is done here too (slot_insn). Several in a row are done in one trap. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../uaccess.h"
#include "../common/softfp.h"
#include "mips.h"

#define FIR 0x00130000u                 /* what the emulated FPU says it has: words, doubles, singles */
#define FCSR_WRITABLE 0xFF83FFFFu       /* (the emulated FPU's) */
#define FCSR_CAUSE    0x0003F000u
#define FCSR_2008     0x00040000u       /* NaNs as IEEE 754-2008 has them (a P5600's FPU; read-only) */
#define IN_A_ROW 64

struct why { uint32_t vector, addr; };  /* the exception an instruction ends in */

uint32_t fpu_id(void);                  /* entry.S */
uint32_t fpu_fir(void) { return fpu_there ? fpu_id() : FIR; }

static uint32_t get_s(const struct fpstate *fp, uint32_t n) { return (uint32_t)(n & 1 ? fp->d[n >> 1] >> 32 : fp->d[n >> 1]); }

static void set_s(struct fpstate *fp, uint32_t n, uint32_t v)
{
    uint64_t *d = &fp->d[n >> 1];
    *d = n & 1 ? (*d & 0xFFFFFFFFu) | (uint64_t)v << 32 : (*d >> 32 << 32) | v;
}

static uint64_t get_f(const struct fpstate *fp, uint32_t n, int dbl) { return dbl ? fp->d[n >> 1] : get_s(fp, n); }

static void set_f(struct fpstate *fp, uint32_t n, int dbl, uint64_t v)
{
    if (dbl)
        fp->d[n >> 1] = v;
    else
        set_s(fp, n, (uint32_t)v);
}

static int condition(const struct fpstate *fp, uint32_t cc) { return fp->fcsr >> (cc ? 24 + cc : 23) & 1; }

/* 1, or -1: no such memory for it */
static int load(uint32_t at, void *to, uint32_t n, struct why *why)
{
    if (at < USER_TOP && n <= USER_TOP - at && !copy_from_user(to, at, n))
        return 1;
    *why = (struct why){ EXC_TLBL, at };
    return -1;
}

static int store(uint32_t at, const void *from, uint32_t n, struct why *why)
{
    if (at < USER_TOP && n <= USER_TOP - at && !copy_to_user(at, from, n))
        return 1;
    *why = (struct why){ EXC_TLBS, at };
    return -1;
}

/* what the arithmetic met, into FCSR: 1, or -1: the program wants the exception */
static int raise(struct fpstate *fp, const struct softfp *c, struct why *why)
{
    uint32_t f = c->flags;
    fp->fcsr = (fp->fcsr & ~FCSR_CAUSE) | f << 12;
    if (fp->fcsr >> 7 & f) {
        *why = (struct why){ EXC_FP, 0 };
        return -1;
    }
    fp->fcsr |= f << 2;
    return 1;
}

static struct softfp context(const struct fpstate *fp)
{
    return (struct softfp){ .round = fp->fcsr & 3, .flush = fp->fcsr >> 24 & 1, .snan_set = !(fp->fcsr & FCSR_2008),
                            .tiny_traps = fp->fcsr >> 8 & 1 };
}

/* the operations on registers: COP1 with a format of S, D or W */
static int operate(struct trapframe *tf, struct fpstate *fp, uint32_t w, struct why *why)
{
    uint32_t fmt = w >> 21 & 31, ft = w >> 16 & 31, fs = w >> 11 & 31, fd = w >> 6 & 31, op = w & 63;
    int dbl = fmt == 17, to = dbl;
    struct softfp c = context(fp);
    if (fmt == 20) {                    /* CVT.S.W, CVT.D.W */
        if (op != 0x20 && op != 0x21)
            return 0;
        to = op & 1;
        if (to && (fd & 1))
            return 0;
        uint64_t v = sf_from_int(&c, (int32_t)get_s(fp, fs), to);
        int r = raise(fp, &c, why);
        if (r > 0)
            set_f(fp, fd, to, v);
        return r;
    }
    int two = op < 4 || op >= 0x30;     /* (ft is an operand) */
    int narrow = (op >= 0x0C && op <= 0x0F) || op == 0x24 || op == 0x20 || op >= 0x30;      /* (fd is not a double) */
    if ((fmt != 16 && fmt != 17) || (dbl && ((fs & 1) || (two && (ft & 1)) || (!narrow && (fd & 1)))))
        return 0;
    uint64_t a = get_f(fp, fs, dbl), b = two ? get_f(fp, ft, dbl) : 0, v, sign = 1ULL << (dbl ? 63 : 31);
    uint64_t one = dbl ? 0x3FFULL << 52 : 0x7FULL << 23;
    switch (op) {
    case 0: v = sf_add(&c, a, b, dbl); break;
    case 1: v = sf_add(&c, a, b ^ ((b & ~sign) > (dbl ? 0x7FFULL << 52 : 0xFFULL << 23) ? 0 : sign), dbl); break;
    case 2: v = sf_mul(&c, a, b, dbl); break;
    case 3: v = sf_div(&c, a, b, dbl); break;
    case 4: v = sf_sqrt(&c, a, dbl); break;
    case 0x15: v = sf_div(&c, one, a, dbl); break;      /* RECIP */
    case 0x16: v = sf_div(&c, one, sf_sqrt(&c, a, dbl), dbl); break;
    case 5: set_f(fp, fd, dbl, a & ~sign); return 1;
    case 6: set_f(fp, fd, dbl, a); return 1;
    case 7: set_f(fp, fd, dbl, a ^ sign); return 1;
    case 0x11:                          /* MOVF, MOVT */
        if (condition(fp, ft >> 2) == (int)(ft & 1))
            set_f(fp, fd, dbl, a);
        return 1;
    case 0x12: case 0x13:               /* MOVZ, MOVN */
        if ((tf->x[ft] != 0) == (op & 1))
            set_f(fp, fd, dbl, a);
        return 1;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F:         /* ROUND, TRUNC, CEIL, FLOOR.W: FCSR's numbers in this order */
        c.round = op & 3;
        /* fall through */
    case 0x24:                          /* CVT.W */
        v = (uint32_t)sf_to_int(&c, a, dbl);
        if (c.flags & SF_INVALID)       /* (with the newer NaNs: 0 for one, else the end it is past) */
            v = !(fp->fcsr & FCSR_2008) ? 0x7FFFFFFF : (a & ~sign) > (dbl ? 0x7FFULL << 52 : 0xFFULL << 23) ? 0 :
                a & sign ? 1u << 31 : 0x7FFFFFFF;
        to = 0;
        break;
    case 0x20: case 0x21:               /* CVT.S, CVT.D */
        to = op & 1;
        if (to == dbl || (to && (fd & 1)))
            return 0;
        v = sf_convert(&c, a, to);
        break;
    default: {
        if (op < 0x30)
            return 0;
        int is = sf_compare(&c, a, b, dbl, op & 8), r = raise(fp, &c, why);
        uint32_t cc = fd >> 2, bit = 1u << (cc ? 24 + cc : 23);
        if (r > 0)
            fp->fcsr = ((is & SF_UNORDERED && op & 1) || (is & SF_EQUAL && op & 2) || (is & SF_LESS && op & 4))
                     ? fp->fcsr | bit : fp->fcsr & ~bit;
        return r;
    }
    }
    int r = raise(fp, &c, why);
    if (r > 0)
        set_f(fp, fd, to, v);
    return r;
}

/* COP1X: loads and stores by two registers, and a product and a sum (each rounded, as before release 6) */
static int cop1x(struct trapframe *tf, struct fpstate *fp, uint32_t w, struct why *why)
{
    uint32_t op = w & 63, fr = w >> 21 & 31, ft = w >> 16 & 31, fs = w >> 11 & 31, fd = w >> 6 & 31, at = tf->x[fr] + tf->x[ft], v;
    int dbl = op & 1, r;
    uint64_t d;
    switch (op) {
    case 0x00:                          /* LWXC1 */
        if ((r = load(at, &v, 4, why)) > 0)
            set_s(fp, fd, v);
        return r;
    case 0x05: at &= ~7u;               /* LUXC1 */
        /* fall through */
    case 0x01:                          /* LDXC1 */
        if (fd & 1)
            return 0;
        if ((r = load(at, &d, 8, why)) > 0)
            fp->d[fd >> 1] = d;
        return r;
    case 0x08:                          /* SWXC1 */
        v = get_s(fp, fs);
        return store(at, &v, 4, why);
    case 0x0D: at &= ~7u;               /* SUXC1 */
        /* fall through */
    case 0x09:                          /* SDXC1 */
        return fs & 1 ? 0 : store(at, &fp->d[fs >> 1], 8, why);
    case 0x0F:                          /* PREFX */
        return 1;
    case 0x20: case 0x21: case 0x28: case 0x29: case 0x30: case 0x31: case 0x38: case 0x39: {   /* MADD, MSUB, NMADD, NMSUB */
        if (dbl && ((fr | ft | fs | fd) & 1))
            return 0;
        struct softfp c = context(fp);
        uint64_t sign = 1ULL << (dbl ? 63 : 31), max = dbl ? 0x7FFULL << 52 : 0xFFULL << 23, z = get_f(fp, fr, dbl);
        if ((op & 8) && (z & ~sign) <= max)
            z ^= sign;
        uint64_t x = sf_add(&c, sf_mul(&c, get_f(fp, fs, dbl), get_f(fp, ft, dbl), dbl), z, dbl);
        if ((op & 0x10) && (x & ~sign) <= max)
            x ^= sign;
        if ((r = raise(fp, &c, why)) > 0)
            set_f(fp, fd, dbl, x);
        return r;
    }
    }
    return 0;
}

static int is_fp(uint32_t w)
{
    uint32_t op = w >> 26;
    return op == 0x11 || op == 0x13 || op == 0x31 || op == 0x35 || op == 0x39 || op == 0x3D || (op == 0 && (w & 63) == 1);
}

static int is_branch(uint32_t w) { return w >> 26 == 0x11 && (w >> 21 & 31) == 8; }

/* any floating-point instruction but a branch: 1: done; 0: not one that
   exists; -1: an exception (why), nothing changed but FCSR's cause */
static int fp_insn(struct trapframe *tf, struct fpstate *fp, uint32_t w, struct why *why)
{
    uint32_t op = w >> 26, rs = w >> 21 & 31, rt = w >> 16 & 31, rd = w >> 11 & 31, v;
    uint32_t at = tf->x[rs] + (uint32_t)(int32_t)(int16_t)w;
    int r = 1;
    uint64_t d;
    switch (op) {
    case 0:                             /* MOVF, MOVT of the CPU's registers */
        if (condition(fp, rt >> 2) == (int)(rt & 1))
            tf->x[rd] = tf->x[rs];
        break;
    case 0x31:                          /* LWC1 */
        if ((r = load(at, &v, 4, why)) > 0)
            set_s(fp, rt, v);
        return r;
    case 0x35:                          /* LDC1 */
        if (rt & 1)
            return 0;
        if ((r = load(at, &d, 8, why)) > 0)
            fp->d[rt >> 1] = d;
        return r;
    case 0x39:                          /* SWC1 */
        v = get_s(fp, rt);
        return store(at, &v, 4, why);
    case 0x3D:                          /* SDC1 */
        return rt & 1 ? 0 : store(at, &fp->d[rt >> 1], 8, why);
    case 0x13:
        return cop1x(tf, fp, w, why);
    default:
        switch (rs) {
        case 0: tf->x[rt] = get_s(fp, rd); break;                               /* MFC1 */
        case 3: tf->x[rt] = (uint32_t)(fp->d[rd >> 1] >> 32); break;            /* MFHC1 */
        case 4: set_s(fp, rd, tf->x[rt]); break;                                /* MTC1 */
        case 7: set_s(fp, rd | 1, tf->x[rt]); break;                            /* MTHC1 */
        case 2:                         /* CFC1: FIR, parts of FCSR, FCSR */
            v = fp->fcsr;
            tf->x[rt] = rd == 0 ? fpu_fir() : rd == 25 ? (v >> 24 & 0xFE) | (v >> 23 & 1) : rd == 26 ? v & 0x3F07C :
                        rd == 28 ? (v & 0xF83) | (v >> 22 & 4) : rd == 31 ? v : 0;
            break;
        case 6: {                       /* CTC1 */
            uint32_t to = tf->x[rt], f = fp->fcsr;
            switch (rd) {
            case 25: f = (f & 0x017FFFFF) | (to & 0xFE) << 24 | (to & 1) << 23; break;
            case 26: f = (f & ~0x3F07Cu) | (to & 0x3F07C); break;
            case 28: f = (f & ~0x1000F83u) | (to & 0xF83) | (to & 4) << 22; break;
            case 31: f = to & FCSR_WRITABLE; break;
            default: return 1;
            }
            fp->fcsr = f;
            if ((f >> 12 & 63) & ((f >> 7 & 31) | 32)) {        /* (a cause with its enable: at once) */
                *why = (struct why){ EXC_FP, 0 };
                return -1;
            }
            return 1;
        }
        default:
            return operate(tf, fp, w, why);
        }
    }
    tf->x[0] = 0;
    return 1;
}

/* an instruction in a branch's delay slot, done here as the branch was: the
   release 2 instructions a compiler puts there. 0: another one */
static int slot_insn(struct trapframe *tf, uint32_t w, struct why *why)
{
    uint32_t *x = tf->x, rt = w >> 16 & 31, rd = w >> 11 & 31, sa = w >> 6 & 31, s = x[w >> 21 & 31], t = x[rt], v = 0;
    uint32_t low = w & 0xFFFF, imm = (uint32_t)(int32_t)(int16_t)w, at = s + imm;
    uint64_t p;
    uint16_t h;
    uint8_t b[4];
    int r, n;
    switch (w >> 26) {
    case 0:
        switch (w & 63) {
        case 0x00: v = t << sa; break;
        case 0x02: v = (w >> 21 & 1) && sa ? t >> sa | t << (32 - sa) : t >> sa; break;         /* SRL, ROTR */
        case 0x03: v = (uint32_t)((int32_t)t >> sa); break;
        case 0x04: v = t << (s & 31); break;
        case 0x06: v = (sa & 1) && (s & 31) ? t >> (s & 31) | t << (32 - (s & 31)) : t >> (s & 31); break;
        case 0x07: v = (uint32_t)((int32_t)t >> (s & 31)); break;
        case 0x0A: v = t ? x[rd] : s; break;
        case 0x0B: v = t ? s : x[rd]; break;
        case 0x0F: return 1;            /* SYNC */
        case 0x10: v = tf->hi; break;
        case 0x11: tf->hi = s; return 1;
        case 0x12: v = tf->lo; break;
        case 0x13: tf->lo = s; return 1;
        case 0x18: p = (uint64_t)((int64_t)(int32_t)s * (int32_t)t); tf->hi = (uint32_t)(p >> 32), tf->lo = (uint32_t)p; return 1;
        case 0x19: p = (uint64_t)s * t; tf->hi = (uint32_t)(p >> 32), tf->lo = (uint32_t)p; return 1;
        case 0x1A:                      /* (by zero, or -2^31 by -1: any result) */
            if (t && !(s == 1u << 31 && t == ~0u))
                tf->lo = (uint32_t)((int32_t)s / (int32_t)t), tf->hi = (uint32_t)((int32_t)s % (int32_t)t);
            else
                tf->lo = s, tf->hi = 0;
            return 1;
        case 0x1B:
            if (t)
                tf->lo = s / t, tf->hi = s % t;
            return 1;
        case 0x20: case 0x22:           /* ADD, SUB */
            if ((w & 2) ? __builtin_sub_overflow((int32_t)s, (int32_t)t, (int32_t *)&v)
                        : __builtin_add_overflow((int32_t)s, (int32_t)t, (int32_t *)&v)) {
                *why = (struct why){ EXC_OVERFLOW, 0 };
                return -1;
            }
            break;
        case 0x21: v = s + t; break;
        case 0x23: v = s - t; break;
        case 0x24: v = s & t; break;
        case 0x25: v = s | t; break;
        case 0x26: v = s ^ t; break;
        case 0x27: v = ~(s | t); break;
        case 0x2A: v = (int32_t)s < (int32_t)t; break;
        case 0x2B: v = s < t; break;
        case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x36:       /* TGE, TGEU, TLT, TLTU, TEQ, TNE */
            n = w & 7;
            if (n == 0 ? (int32_t)s >= (int32_t)t : n == 1 ? s >= t : n == 2 ? (int32_t)s < (int32_t)t :
                n == 3 ? s < t : n == 4 ? s == t : s != t) {
                *why = (struct why){ EXC_TRAP, 0 };
                return -1;
            }
            return 1;
        default: return 0;
        }
        x[rd] = v;
        break;
    case 0x08:                          /* ADDI */
        if (__builtin_add_overflow((int32_t)s, (int32_t)imm, (int32_t *)&v)) {
            *why = (struct why){ EXC_OVERFLOW, 0 };
            return -1;
        }
        x[rt] = v;
        break;
    case 0x09: x[rt] = s + imm; break;
    case 0x0A: x[rt] = (int32_t)s < (int32_t)imm; break;
    case 0x0B: x[rt] = s < imm; break;
    case 0x0C: x[rt] = s & low; break;
    case 0x0D: x[rt] = s | low; break;
    case 0x0E: x[rt] = s ^ low; break;
    case 0x0F: x[rt] = low << 16; break;
    case 0x1C:
        p = (uint64_t)tf->hi << 32 | tf->lo;
        switch (w & 63) {
        case 0x00: p += (uint64_t)((int64_t)(int32_t)s * (int32_t)t); break;    /* MADD, MADDU, MSUB, MSUBU */
        case 0x01: p += (uint64_t)s * t; break;
        case 0x04: p -= (uint64_t)((int64_t)(int32_t)s * (int32_t)t); break;
        case 0x05: p -= (uint64_t)s * t; break;
        case 0x02: x[rd] = s * t; break;                                        /* MUL */
        case 0x20: x[rd] = s ? (uint32_t)__builtin_clz(s) : 32; break;
        case 0x21: x[rd] = ~s ? (uint32_t)__builtin_clz(~s) : 32; break;
        default: return 0;
        }
        tf->hi = (uint32_t)(p >> 32), tf->lo = (uint32_t)p;
        break;
    case 0x1F:
        n = (int)rd + 1;
        switch (w & 63) {
        case 0x00:                      /* EXT */
            if (sa + (uint32_t)n > 32)
                return 0;
            x[rt] = s >> sa & (n == 32 ? ~0u : (1u << n) - 1);
            break;
        case 0x04:                      /* INS */
            if (n <= (int)sa)
                return 0;
            v = (n - (int)sa == 32 ? ~0u : (1u << (n - (int)sa)) - 1) << sa;
            x[rt] = (t & ~v) | (s << sa & v);
            break;
        case 0x20:
            switch (sa) {
            case 0x02: x[rd] = (t & 0x00FF00FF) << 8 | (t >> 8 & 0x00FF00FF); break;    /* WSBH */
            case 0x10: x[rd] = (uint32_t)(int32_t)(int8_t)t; break;
            case 0x18: x[rd] = (uint32_t)(int32_t)(int16_t)t; break;
            default: return 0;
            }
            break;
        default: return 0;
        }
        break;
    case 0x20: case 0x24:               /* LB, LBU */
        if ((r = load(at, b, 1, why)) <= 0)
            return r;
        x[rt] = w >> 28 & 1 ? b[0] : (uint32_t)(int32_t)(int8_t)b[0];
        break;
    case 0x21: case 0x25:
        if ((r = load(at, &h, 2, why)) <= 0)
            return r;
        x[rt] = w >> 28 & 1 ? h : (uint32_t)(int32_t)(int16_t)h;
        break;
    case 0x23:
        if ((r = load(at, &v, 4, why)) <= 0)
            return r;
        x[rt] = v;
        break;
    case 0x22: case 0x26: case 0x2A: case 0x2E:         /* LWL, LWR, SWL, SWR: the part of a word up to, or from, at */
        n = (w >> 28 & 1) ? 0 : (int)(at & 3);          /* (big-endian: left is from at on) */
        r = (w >> 28 & 1) ? (int)(at & 3) + 1 : 4 - n;  /* how many bytes */
        for (int i = 0; i < 4; i++)
            b[i] = (uint8_t)(t >> (24 - 8 * i));
        uint8_t *part = (w >> 28 & 1) ? b + 4 - r : b;
        uint32_t from = (w >> 28 & 1) ? at & ~3u : at;
        n = r;
        if (w >> 26 >= 0x28)
            return store(from, part, (uint32_t)n, why);
        if ((r = load(from, part, (uint32_t)n, why)) <= 0)
            return r;
        x[rt] = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        break;
    case 0x28: b[0] = (uint8_t)t; return store(at, b, 1, why);
    case 0x29: h = (uint16_t)t; return store(at, &h, 2, why);
    case 0x2B: return store(at, &t, 4, why);
    case 0x33: return 1;                /* PREF */
    default: return 0;
    }
    x[0] = 0;
    return 1;
}

/* the instruction at tf's place, and past it (as fp_insn) */
static int step(struct trapframe *tf, struct fpstate *fp, uint32_t w, uint32_t branch, struct why *why)
{
    uint32_t pc = tf->pc, s = 0;
    int r;
    if (!is_branch(w)) {
        if (insn_next(tf, (tf->cause & CAUSE_BD) != 0, branch) < 0)     /* (the registers as the branch read them) */
            return 0;
        if ((r = fp_insn(tf, fp, w, why)) <= 0)
            tf->pc = pc;
        return r;
    }
    if (tf->cause & CAUSE_BD)
        return 0;
    if (condition(fp, w >> 18 & 7) != (int)(w >> 16 & 1)) {
        tf->pc = pc + (w >> 17 & 1 ? 8 : 4);    /* (BC1FL, BC1TL: over it) */
        return 1;
    }
    if (load(pc + 4, &s, 4, why) < 0)
        return -1;
    if (s && (r = is_branch(s) ? 0 : is_fp(s) ? fp_insn(tf, fp, s, why) : slot_insn(tf, s, why)) <= 0) {
        tf->cause |= CAUSE_BD;
        return r;
    }
    tf->pc = pc + 4 + ((uint32_t)(int32_t)(int16_t)w << 2);
    return 1;
}

/* 1: one instruction or more done. Else tf says which exception it was */
int fp_emulate(struct trapframe *tf)
{
    struct fpstate *fp = current->arch.fp;
    struct why why = { tf->vector, tf->addr };
    int r = 0, done = 0;
    arch_thread_sync(current);
    if (fpu_there)
        fp->fcsr &= ~FCSR_CAUSE;
    while (done < (fpu_there ? 1 : IN_A_ROW)) {
        uint32_t w, branch = 0, slot = tf->cause & CAUSE_BD ? 4 : 0;
        if ((tf->pc & 3) || load(tf->pc + slot, &w, 4, &why) < 0 || (slot && load(tf->pc, &branch, 4, &why) < 0) || !is_fp(w))
            break;
        if ((r = step(tf, fp, w, branch, &why)) <= 0)
            break;
        tf->cause &= ~CAUSE_BD;
        done++;
    }
    if (fpu_there && done)
        fpu_restore(fp);
    if (!done && r < 0) {
        tf->vector = why.vector;
        tf->addr = why.addr;
    } else if (!done && tf->vector == EXC_FP) {
        tf->vector = EXC_NO_INSN;
    }
    return done > 0;
}
