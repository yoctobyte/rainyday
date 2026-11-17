/* Gibux on the ESP32-S3 (ticket 0014): programs at fixed addresses in the
   user window. Built with FIXED=1 (tests/xtensa/prog-fixed.ld), this runs
   its code in place from flash, reads a constant from flash through the
   data bus, and keeps its own data at 0x3D400000. It runs itself as /init2
   (vfork + exec, so that two processes have the same addresses): the child
   changes its copy of the globals, and the parent must still see its own
   while both run, taking turns (sched_yield), and after the child's exit;
   three rounds. Run:
   FIXED=1 tools/esp32-exec.sh init=tests/xtensa/fixed.c init2=tests/xtensa/fixed.c */
#define NR_write 13
#define NR_clone 116
#define NR_execve 117
#define NR_exit 118
#define NR_wait4 121
#define NR_sched_yield 219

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

static const char greeting[] = "fixed: constant from flash\n";    /* .rodata: flash, data bus */
int counter = 100;                      /* .data: the process's own */
static char big[70000];                 /* .bss over a 64 KiB page */

__asm__(".text\n.align 4\n.global _start\n_start:\n"
        "entry a1, 32\naddi a6, a1, 32\ncall4 cmain\n");

void cmain(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    if ((unsigned long)&counter != 0x3D400000 || (unsigned long)cmain < 0x43000000) {
        say("fixed: FAILED: not at the window's addresses\n");
        sc(NR_exit, 1, 0, 0, 0);
    }
    if (argc > 1) {                     /* the child: its own globals, the same addresses */
        int ok = counter == 100 && big[69999] == 0;
        counter = 7;
        big[69999] = 'c';
        for (int i = 0; i < 3; i++)
            sc(NR_sched_yield, 0, 0, 0, 0);     /* (the parent runs meanwhile, if it can) */
        sc(NR_exit, ok && counter == 7 && big[69999] == 'c' ? 0 : 1, 0, 0, 0);
    }
    say(greeting);
    int bad = 0;
    for (int round = 0; round < 3; round++) {
        counter++;
        big[69999] = 'p';
        char *av[] = { (char *)"/init2", (char *)"child", 0 };
        char *ev[] = { 0 };
        long pid = sc(NR_clone, 0x4100 | 17, 0, 0, 0);
        if (pid == 0) {
            sc(NR_execve, (long)"/init2", (long)av, (long)ev, 0);
            sc(NR_exit, 127, 0, 0, 0);
        }
        for (int i = 0; i < 3; i++) {   /* both run: a window switch at each turn */
            sc(NR_sched_yield, 0, 0, 0, 0);
            if (counter != 101 + round || big[69999] != 'p')
                bad = 1;
        }
        int status = -1;
        sc(NR_wait4, pid, (long)&status, 0, 0);
        if (status != 0 || counter != 101 + round || big[69999] != 'p')
            bad = 1;
    }
    say(bad ? "fixed: FAILED\n" : "fixed: ok\n");
    sc(NR_exit, 0, 0, 0, 0);
}
