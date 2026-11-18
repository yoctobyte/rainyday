/* sys/bitops.h ilog2() as an array size: __builtin_constant_p(x) ? (constant
 * arithmetic) : fls64(x) - 1. gcc folds the dead branch; pxx refuses the call:
 * "'fls64' is a function -- a constant expression cannot call one" */
static __inline int fls64(unsigned long x) { return x ? 64 - __builtin_clzl(x) : 0; }
#define ilog2(x) (__builtin_constant_p(x) ? ((x) >= 256 ? 8 : 1) : fls64(x) - 1)
int f(unsigned long y) { return ilog2(y); }
int t[ilog2(1000)];
