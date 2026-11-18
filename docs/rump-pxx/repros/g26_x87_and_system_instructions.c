/* x86/include/cpufunc.h: pxx's assembler lacks fnclex, fnstcw, fnstsw, fldcw,
 * fnsave, frstor, fwait, clts, wbinvd, invd. The header defines them as static
 * inline functions; pxx assembles even the unused ones, so every file that
 * includes <machine/cpufunc.h> stops here (204 of 488 at 6ee4a858b8). */
static __inline void fnclex(void) { __asm volatile ("fnclex"); }
static __inline void fnstcw(unsigned short *val) { __asm volatile ("fnstcw %[val]" : [val] "=m" (*val)); }
static __inline void fnstsw(unsigned short *val) { __asm volatile ("fnstsw %[val]" : [val] "=m" (*val)); }
static __inline void fldcw(unsigned short *val) { __asm volatile ("fldcw %[val]" : : [val] "m" (*val)); }
static __inline void fnsave(void *area) { __asm volatile ("fnsave %[area]" : [area] "=m" (*(char (*)[108])area) : : "memory"); }
static __inline void frstor(const void *area) { __asm volatile ("frstor %[area]" : : [area] "m" (*(const char (*)[108])area) : "memory"); }
static __inline void fwait(void) { __asm volatile ("fwait"); }
static __inline void clts(void) { __asm volatile ("clts" ::: "memory"); }
static __inline void wbinvd(void) { __asm volatile ("wbinvd" ::: "memory"); }
static __inline void invd(void) { __asm volatile ("invd" ::: "memory"); }
int unrelated(void) { return 0; }
