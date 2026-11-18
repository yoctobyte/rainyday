/* Rainyday on the ESP32-S3 (ticket 0014): MOVSP's exception (cause 5,
   AllocaCause). A frame that changes size (alloca, a variable-length array;
   pxx's prologue for large frames) moves its stack pointer with MOVSP, which
   traps while its caller's frames are still in the register file: the
   kernel moves the caller's saved a0..a3 to below the new stack pointer
   and does the MOVSP. Here, nested calls each make a system call (which
   spills the frames below) and then take an alloca block and a VLA; the
   values and the returns must survive.
   Build: tools/esp32-hello.sh tests/xtensa/alloca.c */
#define NR_write 13
#define NR_exit 118
#define NR_getpid 120

static long sc3(long n, long a, long b, long c)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4) : "memory");
    return a2;
}

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc3(NR_write, 1, (long)s, n);
}

__attribute__((noinline)) static long nest(int depth, int n)
{
    sc3(NR_getpid, 0, 0, 0);            /* the callers' frames to the stack */
    volatile char *a = __builtin_alloca(n);
    volatile long v[n / 8 + 1];
    for (int i = 0; i < n; i++)
        a[i] = (char)(depth + i);
    for (int i = 0; i < n / 8 + 1; i++)
        v[i] = depth * 1000 + i;
    long below = depth ? nest(depth - 1, n + 24) : 0;
    long sum = 0;
    for (int i = 0; i < n; i++)
        sum += a[i] == (char)(depth + i);
    for (int i = 0; i < n / 8 + 1; i++)
        sum += v[i] == depth * 1000 + i;
    return below + (sum == n + n / 8 + 1);
}

void _start(void)
{
    long ok = 0;
    for (int r = 0; r < 4; r++)
        ok += nest(12, 40);
    say(ok == 4 * 13 ? "alloca: ok\n" : "alloca: FAILED\n");
    sc3(NR_exit, 0, 0, 0);
}
