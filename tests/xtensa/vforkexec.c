/* Rainyday on the ESP32-S3 (ticket 0014): what a shell does to run a
   command without an MMU. vfork, the child execs /init2 (its arguments
   and environment from the parent's memory), the parent waits; three
   times, so the memory of each exec comes back. Then a child that execs
   a missing program and _exits 127, as a shell's does.
   Build: tools/esp32-hello.sh tests/xtensa/vforkexec.c, with /init2 in
   the initramfs (tools/esp32-exec.sh does both). */
#define NR_write 13
#define NR_clone 116
#define NR_execve 117
#define NR_exit 118
#define NR_wait4 121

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

static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        say("vforkexec: FAILED: ");
        say(what);
        say("\n");
        bad = 1;
    }
}

/* the child runs on the parent's stack until it execs: one frame, as a
   shell's vfork path */
static long spawn(const char *path)
{
    char *argv[] = { (char *)path, (char *)"arg", 0 };
    char *envp[] = { (char *)"HOME=/", 0 };
    long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0);
    if (pid == 0) {
        long e = sc(NR_execve, (long)path, (long)argv, (long)envp, 0);
        sc(NR_exit, e == -2 ? 127 : 100 - e, 0, 0, 0);   /* (127: not found; else 100 + errno) */
    }
    return pid;
}

void _start(void)
{
    for (int round = 0; round < 3; round++) {
        long pid = spawn("/init2");
        check(pid > 0, "vfork");
        int status = -1;
        check(sc(NR_wait4, pid, (long)&status, 0, 0) == pid, "wait4");
        if (status != 0) {
            static char m[] = "vforkexec: /init2's status 0x0000\n";
            for (int i = 0; i < 4; i++)
                m[29 + i] = "0123456789abcdef"[(status >> (12 - 4 * i)) & 15];
            say(m);
        }
        check(status == 0, "/init2 exited 0");
    }
    long pid = spawn("/nonexistent");
    int status = -1;
    check(sc(NR_wait4, pid, (long)&status, 0, 0) == pid, "wait4 (missing program)");
    check(((status >> 8) & 255) == 127, "a failed exec: the child exits 127");
    say(bad ? "vforkexec: FAILED\n" : "vforkexec: ok\n");
    sc(NR_exit, 0, 0, 0, 0);
}
