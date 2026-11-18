/* Rainyday on the ESP32-S3 (ticket 0014): vfork, the way a no-MMU shell
   starts a program. Calls deep enough to spill the register windows on
   both sides of the system calls; clone(CLONE_VM | CLONE_VFORK) with
   Xtensa's argument order; the child writes and exits, the parent waits
   and checks its status and that its own frames survived.
   Build: as hello.c (tools/esp32-hello.sh tests/xtensa/vfork.c). */
#define NR_write   13
#define NR_exit    118
#define NR_clone   116
#define NR_wait4   121
#define CLONE_VM    0x100
#define CLONE_VFORK 0x4000
#define SIGCHLD     17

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

static void say_hex(const char *what, unsigned long v)
{
    char b[12];
    for (int i = 0; i < 8; i++)
        b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[8] = ' ';
    b[9] = 0;
    say(what);
    say(b);
}

/* a sum through 24 frames, a write at the bottom */
static int __attribute__((noinline)) deep(int n, const char *s)
{
    if (n == 0) {
        say(s);
        return 0;
    }
    return n + deep(n - 1, s);
}

void _start(void)
{
    int before = deep(24, "parent: deep before vfork\n");
    long pid = sc(NR_clone, CLONE_VM | CLONE_VFORK | SIGCHLD, 0, 0, 0);
    if (pid == 0) {
        say("child: running on the parent's memory\n");
        sc(NR_exit, 7, 0, 0, 0);
    }
    int status = 0;
    long w = sc(NR_wait4, pid, (long)&status, 0, 0);
    int after = deep(24, "parent: deep after the child\n");
    if (pid > 0 && w == pid && ((status >> 8) & 0xFF) == 7 && before == after)
        say("vfork: ok\n");
    else {
        say_hex("vfork: FAILED: pid ", (unsigned long)pid);
        say_hex("wait ", (unsigned long)w);
        say_hex("status ", (unsigned long)status);
        say_hex("before ", (unsigned long)before);
        say_hex("after ", (unsigned long)after);
        say("\n");
    }
    sc(NR_exit, 0, 0, 0, 0);
}
