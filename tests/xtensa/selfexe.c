/* Rainyday on the ESP32-S3 (ticket 0014): BusyBox NOMMU's re-exec. hush runs
   subshells and backgrounded pipelines by vfork + execve("/proc/self/exe")
   (CONFIG_BUSYBOX_EXEC_PATH): the child, sharing the parent's memory,
   execs the program it is running. Run once without arguments, it does
   that with an argument, and the second run exits 5.
   Build: tools/esp32-hello.sh tests/xtensa/selfexe.c */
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

/* the initial stack (argc, argv...) to C: a1 at entry is it */
__asm__(".text\n.align 4\n.global _start\n_start:\n"
        "entry a1, 32\naddi a6, a1, 32\ncall4 cmain\n");

void cmain(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    if (argc > 1) {
        say("selfexe: re-executed with ");
        say(argv[1]);
        say("\n");
        sc(NR_exit, 5, 0, 0, 0);
    }
    char *av[] = { argv[0], (char *)"again", 0 };
    char *ev[] = { 0 };
    long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0);
    if (pid == 0) {
        sc(NR_execve, (long)"/proc/self/exe", (long)av, (long)ev, 0);
        sc(NR_exit, 127, 0, 0, 0);
    }
    int status = -1;
    long w = sc(NR_wait4, pid, (long)&status, 0, 0);
    say(w == pid && ((status >> 8) & 255) == 5 ? "selfexe: ok\n" : "selfexe: FAILED\n");
    sc(NR_exit, 0, 0, 0, 0);
}
