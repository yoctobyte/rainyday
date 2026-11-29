/* An init that only waits (2 s) and exits: the kernel's own work runs
   meanwhile (ktest=: its self-tests, ktest.c). Linux's Xtensa calls:
   nanosleep 195, exit 118. */
static long sc3(long n, long a, long b, long c)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4) : "memory");
    return a2;
}
static long ts[2] = { 2, 0 };
void _start(void)
{
    sc3(195, (long)ts, 0, 0);
    sc3(118, 0, 0, 0);
}
