/* x86/include/cpufunc.h: pxx assembles inline asm of a static inline function
 * nobody calls, and its assembler lacks invpcid; gcc never emits the function */
struct desc { unsigned long pcid, addr; };
static inline void invpcid(long op, unsigned long pcid, unsigned long va)
{
	struct desc d = { pcid, va };
	__asm volatile("invpcid %[desc],%[op]" : : [desc] "m" (d), [op] "r" (op) : "memory");
}
int unrelated(void) { return 0; }
