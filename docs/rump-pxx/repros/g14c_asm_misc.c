void outb(void) { __asm volatile("outb %%al,%0" :: "N"(0x80), "a"(1)); }
unsigned long long rd(void) { unsigned long long v; __asm volatile("rdtsc" : "=A"(v)); return v; }
unsigned long lo(unsigned long a) { __asm("movl %k0,%k0" : "+r"(a)); return a; }
int named(int a) { int r; __asm("leal 1(%[x]),%[y]" : [y]"=r"(r) : [x]"r"(a)); return r; }
void rep(void *d, unsigned long n) { __asm volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(0) : "memory"); }
int gz(int x) { asm goto("testl %0,%0; jz %l1" :: "r"(x) :: zero); return 1; zero: return 0; }
unsigned long dr0(void) { unsigned long v; __asm volatile("movq %%dr0,%0" : "=r"(v)); return v; }
