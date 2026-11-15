/* sys/dtrace_bsd.h: extern dtrace_..._func_t a, b; */
typedef void (*pf_t)(int);
extern pf_t a, b;
extern void (*c)(int), (*d)(int);
void f(void) { a(1); b(2); c(3); d(4); }
