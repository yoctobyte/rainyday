/* The first Xtensa program for Rainyday (ticket 0014): write(2) and exit(2)
   by Linux's Xtensa system call convention (number in a2, arguments in
   a6, a3, a4), a pointer through a relative relocation, an initialised
   global. Build: tools/esp32-hello.sh. */
static const char msg[] = "hello from a program\n";
static const char *p = msg;
int counter = 5;
static long sc3(long n, long a, long b, long c)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4) : "memory");
    return a2;
}
void _start(void)
{
    sc3(13, 1, (long)p, sizeof msg - 1);   /* write */
    sc3(118, counter - 5, 0, 0);             /* exit */
    for (;;);
}
