void st(int *p) { __asm volatile("movl $1,%0" : "=m"(*p)); }
void inc(volatile unsigned *p) { __asm volatile("lock; incl %0" : "+m"(*p)); }
