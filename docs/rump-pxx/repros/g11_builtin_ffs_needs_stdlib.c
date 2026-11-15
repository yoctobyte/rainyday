/* compile WITHOUT --freestanding: lowers to __pxx_builtin_ffs32 from crtl stdlib.h */
int f(unsigned x) { return __builtin_ffs(x); }
