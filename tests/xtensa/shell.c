/* Rainyday on the ESP32-S3 (ticket 0014): the shell. /sh is BusyBox's hush
   (NOMMU, built by pxx: ~/rainyday-payload/esp32/busybox); this init runs
   it with a script (sh -c) of what a session does: arithmetic, a loop, a
   command substitution, a pipeline of three programs (three processes, the
   same program), an applet's exit status, uname. The script's own output
   ends with "SHELL-OK"; init checks that sh exited 0.
   Run: tools/esp32-exec.sh init=tests/xtensa/shell.c sh=BUSYBOX (FLASH=16MB) */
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

static const char script[] =
    "echo answer $((6 * 7)); "
    "for i in 1 2 3; do echo loop $i; done; "
    "n=$(echo a b c | wc -w); echo words $n; "
    "echo one two three | cat | wc -w; "
    "false; echo false gives $?; "
    "uname -s; "
    "[ $n = 3 ] && echo SHELL-OK";

void _start(void)
{
    char *argv[] = { (char *)"sh", (char *)"-c", (char *)script, 0 };
    char *envp[] = { (char *)"HOME=/", (char *)"PATH=/", 0 };
    long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0);
    if (pid == 0) {
        sc(NR_execve, (long)"/sh", (long)argv, (long)envp, 0);
        sc(NR_exit, 127, 0, 0, 0);
    }
    int status = -1;
    int ok = pid > 0 && sc(NR_wait4, pid, (long)&status, 0, 0) == pid && status == 0;
    say(ok ? "shell: ok\n" : "shell: FAILED: sh did not exit 0\n");
    sc(NR_exit, 0, 0, 0, 0);
}
