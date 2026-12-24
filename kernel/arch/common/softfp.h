/* Rainyday: floating-point arithmetic (IEEE 754, 32 and 64 bits) in whole
   numbers, for CPUs without an FPU or with one that leaves cases to the
   system. A value is its bits, a float's in the low half; dbl says which. */
#ifndef RAINYDAY_SOFTFP_H
#define RAINYDAY_SOFTFP_H
#include <stdint.h>

enum { SF_NEAREST, SF_ZERO, SF_UP, SF_DOWN };
enum { SF_INEXACT = 1, SF_UNDERFLOW = 2, SF_OVERFLOW = 4, SF_DIVZERO = 8, SF_INVALID = 16 };
enum { SF_LESS = 1, SF_EQUAL = 2, SF_GREATER = 4, SF_UNORDERED = 8 };

struct softfp {
    uint8_t round, flags;               /* flags: what happened is added */
    uint8_t flush;                      /* a result too small for a normal number: 0 */
    uint8_t snan_set;                   /* a NaN's top bit says signalling, not quiet (MIPS before 2008) */
    uint8_t tiny_traps;                 /* SF_UNDERFLOW for an exact tiny result too */
};

uint64_t sf_add(struct softfp *c, uint64_t a, uint64_t b, int dbl);
uint64_t sf_mul(struct softfp *c, uint64_t a, uint64_t b, int dbl);
uint64_t sf_div(struct softfp *c, uint64_t a, uint64_t b, int dbl);
uint64_t sf_sqrt(struct softfp *c, uint64_t a, int dbl);
uint64_t sf_convert(struct softfp *c, uint64_t a, int dbl);     /* from the other format to dbl's */
uint64_t sf_from_int(struct softfp *c, int32_t v, int dbl);
int32_t sf_to_int(struct softfp *c, uint64_t a, int dbl);       /* out of range, NaN: SF_INVALID and 0 */
int sf_compare(struct softfp *c, uint64_t a, uint64_t b, int dbl, int signalling);
#endif
