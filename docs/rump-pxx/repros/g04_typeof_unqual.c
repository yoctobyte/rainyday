/* sys/atomic.h with __GNUC__ >= 14: __BEGIN_ATOMIC_LOAD */
volatile long t;
long f(void) { const volatile __typeof__(t) *p = &t; const __typeof_unqual__(*p) v = *p; return v; }
