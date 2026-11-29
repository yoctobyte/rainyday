/* Rainyday on the ESP32-S3 (ticket 0014): programs at fixed addresses in the
   user window. Built with FIXED=1 (tests/xtensa/prog-fixed.ld), this runs
   its code in place from flash, reads a constant from flash through the
   data bus, and keeps its own data at 0x3D400000. It runs itself as /init2
   (vfork + exec, so that two processes have the same addresses): the child
   changes its copy of the globals, and the parent must still see its own
   while both run, taking turns (sched_yield), and after the child's exit;
   three rounds. Its code spans two 64 KiB pages (a pad before cmain), and
   the child checks that its exec cost no copy of them (sysinfo's free
   memory against the parent's, passed as an argument). Run:
   FIXED=1 tools/esp32-exec.sh init=tests/xtensa/fixed.c init2=tests/xtensa/fixed.c */
#define NR_write 13
#define NR_clone 116
#define NR_execve 117
#define NR_exit 118
#define NR_wait4 121
#define NR_sched_yield 219
#define NR_sysinfo 209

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

/* _start goes to cmain through far_main, past 70000 bytes of pad (never
   run): code on the second page */
__asm__(".text\n.align 4\n.global _start\n_start:\n"
        "entry a1, 32\naddi a6, a1, 32\ncall4 far_main\n"
        ".section .text.pad, \"ax\"\n.space 70000\n.align 4\n.global far_main\nfar_main:\n"
        "entry a1, 32\nmov a6, a2\ncall4 cmain\nretw\n.previous\n");
void far_main(long *sp);

static unsigned long freeram(void)
{
    unsigned long b[16];
    sc(NR_sysinfo, (long)b, 0, 0, 0);
    return b[5];                        /* (mem_unit 1) */
}

void cmain(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    if ((unsigned long)&counter != 0x3D400000 || (unsigned long)far_main < 0x43010000) {
        say("fixed: FAILED: not at the window's addresses, or the code in one page\n");
        sc(NR_exit, 1, 0, 0, 0);
    }
    if (argc > 1) {                     /* the child: its own globals, the same addresses */
        unsigned long before = 0;
        for (const char *d = argc > 2 ? argv[2] : "0"; *d; d++)
            before = before * 10 + (unsigned long)(*d - '0');
        if (before - freeram() >= 240 * 1024)  /* (its data's two 64 KiB pages, its 32 KiB stack, the kernel's) */
            sc(NR_exit, 2, 0, 0, 0);    /* its code was copied: two 64 KiB pages more */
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
        char num[12], *q = num + sizeof num - 1;
        unsigned long f = freeram();
        *q = 0;
        do
            *--q = (char)('0' + f % 10);
        while (f /= 10);
        char *av[] = { (char *)"/init2", (char *)"child", q, 0 };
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
