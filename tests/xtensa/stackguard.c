/* Rainyday on the ESP32-S3: a stack overrun is caught. Without an MMU
   nothing faults when a program runs past the bottom of its stack (it
   writes over what lies below); the kernel keeps a pattern in the
   stack's lowest words and a system call that finds it changed sends
   SIGSEGV (mm/nommu.c: ustack_check). Here the program writes into those
   words itself (the stack's bottom: its top, a page boundary above the
   first sp, less the 32 KiB of USER_STACK_SIZE, as it has no
   PT_GNU_STACK), makes a call, and its SIGSEGV handler runs.
   Linux's Xtensa calls: write 13, exit 118, getpid 120, rt_sigaction 226. */
#define NR_write        13
#define NR_exit         118
#define NR_getpid       120
#define NR_rt_sigaction 226
#define SIGSEGV         11
#define STACK_SIZE      (32 << 10)

static long sc(long n, long a, long b, long c, long d)
{
    register long a2 __asm__("a2") = n;
    register long a6 __asm__("a6") = a;
    register long a3 __asm__("a3") = b;
    register long a4 __asm__("a4") = c;
    register long a5 __asm__("a5") = d;
    __asm__ volatile("syscall" : "+r"(a2) : "r"(a6), "r"(a3), "r"(a4), "r"(a5) : "memory");
    return a2;
}

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc(NR_write, 1, (long)s, n, 0);
}

struct ksa {                            /* the kernel's struct sigaction */
    void *handler;
    unsigned long flags;
    void *restorer;
    unsigned long mask[2];
};

static void handler(int sig)
{
    say(sig == SIGSEGV ? "stackguard: ok\n" : "stackguard: FAIL another signal\n");
    sc(NR_exit, 0, 0, 0, 0);
}

void _start(void)
{
    unsigned long sp;
    __asm__ volatile("mov %0, a1" : "=r"(sp));
    struct ksa sa = { (void *)handler, 0, 0, { 0, 0 } };
    if (sc(NR_rt_sigaction, SIGSEGV, (long)&sa, 0, 8) != 0)
        say("stackguard: FAIL rt_sigaction\n");
    sc(NR_getpid, 0, 0, 0, 0);          /* (the guard as it was: no signal) */
    say("stackguard: the guard is whole\n");
    volatile unsigned long *bottom = (volatile unsigned long *)(((sp + 4095) & ~4095UL) - STACK_SIZE);
    bottom[3] = 0;                      /* an overrun's write */
    sc(NR_getpid, 0, 0, 0, 0);
    say("stackguard: FAIL no SIGSEGV after the overrun\n");
    sc(NR_exit, 1, 0, 0, 0);
}
