/* Rainyday armv6: what an ARM1176's floating point unit (VFP11) leaves to
   software ("ARM1176JZF-S TRM", 22 and on): an operand that is subnormal or a
   NaN, a result that may be subnormal. The unit then keeps the instruction in
   FPINST (and one that had already followed it in FPINST2), sets FPEXC.EX, and
   the next floating point instruction, whoever's, is undefined.

   So vfp11_settle does what is left over, before anything looks at the
   registers (fpu_save) or when a program runs into it (vfp11_trap); after it
   the registers are as if the unit had done all itself, and no one else (the
   switch, signals, ptrace) has to know. vfp_do is the arithmetic: IEEE 754 as
   the ARM ARM's pseudocode has it, checked against a CPU that does it in
   hardware by tools/vfptest.sh. No short vectors (FPSCR.LEN): deprecated
   since ARMv7, and not made by compilers. */
#include <stdint.h>
#include "asm/fpu.h"
#include "vfp11.h"

/* FPSCR */
#define IOC 1u                          /* an invalid operation */
#define DZC 2u
#define OFC 4u
#define UFC 8u
#define IXC 16u
#define IDC 128u                        /* a subnormal operand taken as 0 */
#define ROUND(s) ((s) >> 22 & 3)
enum { NEAREST, UP, DOWN, TO_ZERO };
#define FZ  (1u << 24)
#define DN  (1u << 25)
#define LEN (7u << 16)

enum { ZERO, NUMBER, INFINITE, QNAN, SNAN };

/* sig * 2^(exp - 62), its highest bit at 62; a NaN: sig its fraction, as it is */
struct num { int kind, sign, exp; uint64_t sig; };

struct fmt { int fbits, emax; };        /* the fraction's bits; the highest exponent, also the bias */
static const struct fmt fmts[2] = { { 23, 127 }, { 52, 1023 } };

static uint64_t jam(uint64_t v, int n)  /* v >> n, what is lost kept as the lowest bit */
{
    return n <= 0 ? v : n > 63 ? v != 0 : v >> n | ((v << (64 - n)) != 0);
}

static struct num unpack(uint64_t b, int dbl, uint32_t *s)
{
    const struct fmt *f = &fmts[dbl];
    uint64_t frac = b & ((1ULL << f->fbits) - 1);
    int e = (int)(b >> f->fbits) & (2 * f->emax + 1);
    struct num x = { ZERO, (int)(b >> (dbl ? 63 : 31) & 1), 0, 0 };
    if (e == 2 * f->emax + 1) {
        x.kind = !frac ? INFINITE : frac >> (f->fbits - 1) ? QNAN : SNAN;
        x.sig = frac;
    } else if (e) {
        x.kind = NUMBER;
        x.exp = e - f->emax;
        x.sig = (frac | 1ULL << f->fbits) << (62 - f->fbits);
    } else if (frac && (*s & FZ)) {
        *s |= IDC;
    } else if (frac) {
        x.kind = NUMBER;
        x.exp = 1 - f->emax;
        for (x.sig = frac << (62 - f->fbits); !(x.sig >> 62); x.sig <<= 1)
            x.exp--;
    }
    return x;
}

static uint64_t signed_bits(int sign, uint64_t b, int dbl) { return b | (uint64_t)sign << (dbl ? 63 : 31); }
static uint64_t infinite(int sign, int dbl)
{
    return signed_bits(sign, (uint64_t)(2 * fmts[dbl].emax + 1) << fmts[dbl].fbits, dbl);
}
static uint64_t default_nan(int dbl) { return infinite(0, dbl) | 1ULL << (fmts[dbl].fbits - 1); }
static uint64_t invalid(int dbl, uint32_t *s) { *s |= IOC; return default_nan(dbl); }

/* one up, of a result cut off at rem of a whole one (half: its half) */
static int rounds_up(int how, int sign, int odd, uint64_t rem, uint64_t half)
{
    return how == NEAREST ? rem > half || (rem == half && odd) : how == UP ? rem && !sign : how == DOWN ? rem && sign : 0;
}

static uint64_t round_pack(int sign, int exp, uint64_t sig, int dbl, uint32_t *s)
{
    const struct fmt *f = &fmts[dbl];
    int drop = 62 - f->fbits, tiny = exp < 1 - f->emax, how = (int)ROUND(*s);
    if (tiny && (*s & FZ)) {
        *s |= UFC;
        return signed_bits(sign, 0, dbl);
    }
    if (tiny)
        sig = jam(sig, 1 - f->emax - exp);
    uint64_t rem = sig & ((1ULL << drop) - 1), m = sig >> drop;
    m += (uint64_t)rounds_up(how, sign, m & 1, rem, 1ULL << (drop - 1));
    if (rem)
        *s |= IXC | (tiny ? UFC : 0);
    /* (a carry goes on into the exponent by itself) */
    uint64_t b = tiny ? m : ((uint64_t)(exp + f->emax) << f->fbits) + (m - (1ULL << f->fbits));
    if (!tiny && b >= infinite(0, dbl)) {
        *s |= OFC | IXC;
        b = infinite(0, dbl) - (how == TO_ZERO || how == (sign ? UP : DOWN));
    }
    return signed_bits(sign, b, dbl);
}

/* the first signalling one, else the first quiet one: made quiet; or the default one */
static uint64_t nan_of(struct num a, struct num b, int dbl, uint32_t *s)
{
    struct num n = a.kind == SNAN ? a : b.kind == SNAN ? b : a.kind == QNAN ? a : b;
    if (n.kind == SNAN)
        *s |= IOC;
    return *s & DN ? default_nan(dbl) : signed_bits(n.sign, infinite(0, dbl) | 1ULL << (fmts[dbl].fbits - 1) | n.sig, dbl);
}
#define IS_NAN(x) ((x).kind >= QNAN)

static uint64_t add(uint64_t x, uint64_t y, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s), b = unpack(y, dbl, s);
    if (IS_NAN(a) || IS_NAN(b))
        return nan_of(a, b, dbl, s);
    if (a.kind == INFINITE || b.kind == INFINITE) {
        if (a.kind == b.kind && a.sign != b.sign)
            return invalid(dbl, s);
        return infinite(a.kind == INFINITE ? a.sign : b.sign, dbl);
    }
    int none = ROUND(*s) == DOWN;       /* the sign of a - a */
    if (a.kind == ZERO && b.kind == ZERO)
        return signed_bits(a.sign == b.sign ? a.sign : none, 0, dbl);
    if (a.kind == ZERO)
        return round_pack(b.sign, b.exp, b.sig, dbl, s);
    if (b.kind == ZERO)
        return round_pack(a.sign, a.exp, a.sig, dbl, s);
    if (a.exp < b.exp || (a.exp == b.exp && a.sig < b.sig)) {
        struct num t = a;
        a = b;
        b = t;
    }
    uint64_t v = a.sig >> 1, w = jam(b.sig >> 1, a.exp - b.exp);        /* (the lowest bits are 0) */
    v = a.sign == b.sign ? v + w : v - w;
    if (!v)
        return signed_bits(none, 0, dbl);
    int e = a.exp + 1;
    for (; !(v >> 62); v <<= 1)
        e--;
    return round_pack(a.sign, e, v, dbl, s);
}

static uint64_t mul(uint64_t x, uint64_t y, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s), b = unpack(y, dbl, s);
    int sign = a.sign ^ b.sign, e = a.exp + b.exp;
    if (IS_NAN(a) || IS_NAN(b))
        return nan_of(a, b, dbl, s);
    if (a.kind == INFINITE || b.kind == INFINITE)
        return a.kind == ZERO || b.kind == ZERO ? invalid(dbl, s) : infinite(sign, dbl);
    if (a.kind == ZERO || b.kind == ZERO)
        return signed_bits(sign, 0, dbl);
    /* 126 bits, of which the upper 64 */
    uint64_t al = (uint32_t)a.sig, ah = a.sig >> 32, bl = (uint32_t)b.sig, bh = b.sig >> 32;
    uint64_t ll = al * bl, m1 = al * bh, m2 = ah * bl;
    uint64_t mid = (ll >> 32) + (uint32_t)m1 + (uint32_t)m2, lo = mid << 32 | (uint32_t)ll;
    uint64_t hi = ah * bh + (m1 >> 32) + (m2 >> 32) + (mid >> 32);
    uint64_t v = hi << 2 | lo >> 62 | ((lo << 2) != 0);
    if (v >> 63) {
        v = jam(v, 1);
        e++;
    }
    return round_pack(sign, e, v, dbl, s);
}

static uint64_t divide(uint64_t x, uint64_t y, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s), b = unpack(y, dbl, s);
    int sign = a.sign ^ b.sign, e = a.exp - b.exp;
    if (IS_NAN(a) || IS_NAN(b))
        return nan_of(a, b, dbl, s);
    if (a.kind == b.kind && a.kind != NUMBER)
        return invalid(dbl, s);
    if (a.kind == INFINITE)
        return infinite(sign, dbl);
    if (a.kind == ZERO || b.kind == INFINITE)
        return signed_bits(sign, 0, dbl);
    if (b.kind == ZERO) {
        *s |= DZC;
        return infinite(sign, dbl);
    }
    uint64_t rem = a.sig, q = 0;
    if (rem < b.sig) {
        rem <<= 1;
        e--;
    }
    for (int i = 0; i < 63; i++, rem <<= 1) {
        q <<= 1;
        if (rem >= b.sig) {
            rem -= b.sig;
            q |= 1;
        }
    }
    return round_pack(sign, e, q | (rem != 0), dbl, s);
}

static uint64_t root(uint64_t x, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s);
    if (IS_NAN(a))
        return nan_of(a, a, dbl, s);
    if (a.kind == ZERO)
        return signed_bits(a.sign, 0, dbl);
    if (a.sign)
        return invalid(dbl, s);
    if (a.kind == INFINITE)
        return infinite(0, dbl);
    uint64_t m = a.exp & 1 ? a.sig << 1 : a.sig, rem = 0, r = 0;
    for (int i = 0; i < 56; i++, m <<= 2) {     /* two bits of it a time, one of the root */
        rem = rem << 2 | m >> 62;
        uint64_t t = r << 2 | 1;
        r <<= 1;
        if (rem >= t) {
            rem -= t;
            r |= 1;
        }
    }
    return round_pack(0, (a.exp - (a.exp & 1)) / 2, r << 7 | (rem != 0), dbl, s);
}

static void compare(uint64_t x, uint64_t y, int loud, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s), b = unpack(y, dbl, s);
    uint32_t nzcv;
    if (IS_NAN(a) || IS_NAN(b)) {
        if (loud || a.kind == SNAN || b.kind == SNAN)
            *s |= IOC;
        nzcv = 3;
    } else {
        /* (as whole numbers, once the subnormal ones may have become 0) */
        uint64_t top = 1ULL << (dbl ? 63 : 31);
        x = a.kind == ZERO ? 0 : x & (top - 1), y = b.kind == ZERO ? 0 : y & (top - 1);
        int64_t p = a.sign ? -(int64_t)x : (int64_t)x, q = b.sign ? -(int64_t)y : (int64_t)y;
        nzcv = p == q ? 6 : p < q ? 8 : 2;
    }
    *s = (*s & 0x0FFFFFFF) | nzcv << 28;
}

static uint64_t convert(uint64_t x, int from_dbl, uint32_t *s)          /* to the other one */
{
    struct num a = unpack(x, from_dbl, s);
    int to = !from_dbl;
    if (IS_NAN(a)) {
        a.sig = to ? a.sig << 29 : a.sig >> 29;
        return nan_of(a, a, to, s);
    }
    return a.kind == ZERO ? signed_bits(a.sign, 0, to) : a.kind == INFINITE ? infinite(a.sign, to) :
           round_pack(a.sign, a.exp, a.sig, to, s);
}

static uint64_t from_int(uint32_t v, int is_signed, int dbl, uint32_t *s)
{
    int sign = is_signed && v >> 31, e = 62;
    uint64_t m = sign ? 0u - v : v;
    if (!m)
        return 0;
    for (; !(m >> 62); m <<= 1)
        e--;
    return round_pack(sign, e, m, dbl, s);
}

static uint32_t to_int(uint64_t x, int is_signed, int how, int dbl, uint32_t *s)
{
    struct num a = unpack(x, dbl, s);
    uint32_t most = is_signed ? 0x7FFFFFFFu + (uint32_t)a.sign : a.sign ? 0 : 0xFFFFFFFFu;
    if (IS_NAN(a) || a.kind == INFINITE || (a.kind == NUMBER && a.exp > 31)) {
        *s |= IOC;
        return IS_NAN(a) ? 0 : is_signed && a.sign ? 0x80000000u : most;
    }
    if (a.kind == ZERO)
        return 0;
    uint64_t m = jam(a.sig, 60 - a.exp), v = m >> 2;    /* (two bits below the point) */
    if (60 - a.exp > 63)
        m = 1, v = 0;
    v += (uint64_t)rounds_up(how, a.sign, v & 1, m & 3, 2);
    if (v > most) {
        *s |= IOC;
        return most;
    }
    if (m & 3)
        *s |= IXC;
    return is_signed && a.sign ? 0u - (uint32_t)v : (uint32_t)v;
}

/* ---- the instructions ---- */

static uint64_t reg(const struct fpstate *f, int n, int dbl)
{
    return dbl ? f->d[n] : (uint32_t)(f->d[n >> 1] >> (n & 1 ? 32 : 0));
}

static void set_reg(struct fpstate *f, int n, int dbl, uint64_t v)
{
    if (dbl)
        f->d[n] = v;
    else if (n & 1)
        f->d[n >> 1] = (uint32_t)f->d[n >> 1] | v << 32;
    else
        f->d[n >> 1] = (f->d[n >> 1] & 0xFFFFFFFF00000000ULL) | (uint32_t)v;
}

int vfp_do(struct fpstate *f, uint32_t w)
{
    if ((w & 0x0F000E10) != 0x0E000A00 || (f->fpscr & LEN))
        return -1;
    int dbl = w >> 8 & 1;
    /* a register's number: of a double 4 bits, of a single 5, its lowest elsewhere */
#define D(at, low) ((int)(w >> (at) & 15))
#define S(at, low) ((int)((w >> (at) & 15) << 1 | (w >> (low) & 1)))
#define R(at, low) (dbl ? D(at, low) : S(at, low))
    uint32_t *s = &f->fpscr;
    int fd = R(12, 22);
    uint64_t minus = 1ULL << (dbl ? 63 : 31);
    uint64_t d = reg(f, fd, dbl), n = reg(f, R(16, 7), dbl), m = reg(f, R(0, 5), dbl);
    int op = (int)(w >> 20 & 8) | (int)(w >> 19 & 6) | (int)(w >> 6 & 1);      /* p, q, r, s */
    switch (op) {
    case 0: d = add(d, mul(n, m, dbl, s), dbl, s); break;                       /* FMAC */
    case 1: d = add(d, mul(n, m, dbl, s) ^ minus, dbl, s); break;               /* FNMAC */
    case 2: d = add(d ^ minus, mul(n, m, dbl, s), dbl, s); break;               /* FMSC */
    case 3: d = add(d ^ minus, mul(n, m, dbl, s) ^ minus, dbl, s); break;       /* FNMSC */
    case 4: d = mul(n, m, dbl, s); break;
    case 5: d = mul(n, m, dbl, s) ^ minus; break;
    case 6: d = add(n, m, dbl, s); break;
    case 7:
        /* (a NaN taken away stays as it is) */
        d = IS_NAN(unpack(m, dbl, &(uint32_t){ 0 })) ? add(n, m, dbl, s) : add(n, m ^ minus, dbl, s);
        break;
    case 8: d = divide(n, m, dbl, s); break;
    case 15:
        switch ((w >> 16 & 15) << 1 | (w >> 7 & 1)) {
        case 0x00: d = m; break;
        case 0x01: d = m & ~minus; break;
        case 0x02: d = m ^ minus; break;
        case 0x03: d = root(m, dbl, s); break;
        case 0x08: case 0x09: compare(d, m, w >> 7 & 1, dbl, s); return 0;
        case 0x0A: case 0x0B: compare(d, 0, w >> 7 & 1, dbl, s); return 0;
        case 0x0F: set_reg(f, dbl ? S(12, 22) : D(12, 22), !dbl, convert(m, dbl, s)); return 0;
        case 0x10: case 0x11: d = from_int((uint32_t)reg(f, S(0, 5), 0), w >> 7 & 1, dbl, s); break;
        case 0x18: case 0x19: case 0x1A: case 0x1B:
            set_reg(f, S(12, 22), 0, to_int(m, w >> 16 & 1, w >> 7 & 1 ? TO_ZERO : (int)ROUND(*s), dbl, s));
            return 0;
        default: return -1;
        }
        break;
    default: return -1;
    }
    set_reg(f, fd, dbl, d);
    return 0;
}

#ifndef VFP_TEST
/* ---- the unit ---- */

#include "asm/trap.h"
#include "../../errno.h"
#include "../../proc.h"
#include "../../uaccess.h"

#define FPEXC_EX   (1u << 31)
#define FPEXC_EN   (1u << 30)
#define FPEXC_FP2V (1u << 28)

#define read_vfp(r) ({ uint32_t v_; __asm__ volatile (".fpu vfpv2\n\tvmrs %0, " #r : "=r"(v_)); v_; })
#define write_vfp(v, r) __asm__ volatile (".fpu vfpv2\n\tvmsr " #r ", %0" : : "r"((uint32_t)(v)) : "memory")

/* the instructions done in software, on the registers the CPU has now; what
   they raised that the program asked to hear of (FPSCR's enables): SIGFPE */
static void do_them(uint32_t w, uint32_t w2, int two)
{
    static struct fpstate f;            /* (one CPU, the big lock) */
    fpu_save_regs(&f);
    uint32_t was = f.fpscr & 0x9F;
    f.fpscr &= ~0x9Fu;
    int bad = vfp_do(&f, w) < 0 || (two && vfp_do(&f, w2) < 0);
    uint32_t raised = f.fpscr & 0x9F & f.fpscr >> 8;
    f.fpscr |= was;
    fpu_restore_regs(&f);
    if (!current || (!bad && !raised))
        return;
    struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    k.code = bad ? 1 : raised & IOC ? 7 : raised & DZC ? 3 : raised & OFC ? 4 : raised & (UFC | IDC) ? 5 : 6;
    signal_send_info(current, bad ? SIGILL : SIGFPE, &k);       /* (ILL_ILLOPC; FPE_FLTINV and on) */
}

void vfp11_settle(void)
{
    uint32_t e = read_vfp(fpexc);
    if (!(e & FPEXC_EX))
        return;
    uint32_t w = read_vfp(fpinst), w2 = e & FPEXC_FP2V ? read_vfp(fpinst2) : 0;
    write_vfp(FPEXC_EN, fpexc);         /* (from here on the registers may be used) */
    do_them(w, w2, (e & FPEXC_FP2V) != 0);
}

/* as if the unit had left two of them (QEMU's never does): in the
   registers the CPU has, the smallest single and itself added, then twice that */
int vfp11_ktest(void)
{
    struct fpstate was, f = { { 0 }, 0, 0 };
    fpu_save_regs(&was);
    f.d[0] = 1ULL << 32 | 1;            /* s0, s1 */
    f.fpscr = IXC;
    fpu_restore_regs(&f);
    do_them(0xEE301A20, 0xEE711A01, 1); /* fadds s2, s0, s1; fadds s3, s2, s2 */
    fpu_save_regs(&f);
    fpu_restore_regs(&was);
    return f.d[0] == (1ULL << 32 | 1) && f.d[1] == (4ULL << 32 | 2) && f.fpscr == IXC;
}

void vfp11_drop(void)
{
    write_vfp(FPEXC_EN, fpexc);
}

/* an undefined instruction in a program: 1, it goes on (from tf->pc) */
int vfp11_trap(struct trapframe *tf)
{
    if (read_vfp(fpexc) & FPEXC_EX) {   /* (it only ran into what was left: it goes again) */
        vfp11_settle();
        return 1;
    }
    /* asked to hear of inexact results, the unit leaves every operation to us, at once */
    uint32_t w;
    if ((tf->cpsr & PSR_T) || !(read_vfp(fpscr) >> 12 & 1) || copy_from_user(&w, tf->pc, 4) != 0 ||
        (w & 0x0F000E10) != 0x0E000A00 || w >> 28 == 15)
        return 0;
    tf->pc += 4;
    do_them(w, 0, 0);
    return 1;
}
#endif
