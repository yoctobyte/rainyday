/* sys/cdefs.h __BIT() in a static initialiser (every filterops: .f_flags =
 * FILTEROP_ISFD | FILTEROP_MPSAFE) under --freestanding: "AST node kind 5
 * (operator token 31)". A plain (sizeof(long) >= 8) ? 1 : 2 is accepted. */
typedef unsigned long uintmax_t;
#define BIT(n) (((uintmax_t)(n) >= 8 * sizeof(uintmax_t)) ? 0 : ((uintmax_t)1 << (uintmax_t)((n) & (8 * sizeof(uintmax_t) - 1))))
struct fo { int flags; };
static const struct fo f = { .flags = BIT(0) | BIT(1) };
const struct fo *g(void) { return &f; }
