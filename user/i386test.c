/* Rainyday: what only a 32-bit x86 kernel has (0200, 0167): the first calls
   (mmap by a block of memory, socketcall, ipc, waitpid), TLS segments
   (set_thread_area), and a program's worst segment registers and flags, which
   must cost it alone. Prints "i386test: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#include <asm/ldt.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("i386test: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* the call itself, with nothing of a C library's around it */
static long call(long nr, long a, long b, long c, long d, long e)
{
    long r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "0"(nr), "b"(a), "c"(b), "d"(c), "S"(d), "D"(e) : "memory");
    return r;
}

/* the status of a child that runs fn */
static int child(void (*fn)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        fn();
        _exit(0);
    }
    int st = -1;
    check("waitpid(7)", call(7, p, (long)&st, 0, 0, 0) == p);
    return st;
}
static int died(int st, int sig) { return WIFSIGNALED(st) && WTERMSIG(st) == sig; }
static int fine(int st) { return WIFEXITED(st) && WEXITSTATUS(st) == 0; }

static struct user_desc desc(int n, uint32_t base, uint32_t limit)
{
    struct user_desc u;
    memset(&u, 0, sizeof u);
    u.entry_number = n;
    u.base_addr = base;
    u.limit = limit;
    u.seg_32bit = 1;
    u.limit_in_pages = 1;
    u.useable = 1;
    return u;
}

static uint32_t area[1024] = { 0x12345678, 0x9ABCDEF0 };
static int slot;                        /* the entry main got */

static uint32_t by_fs(uint32_t off)
{
    uint32_t v;
    __asm__ volatile ("movl %%fs:(%1), %0" : "=r"(v) : "r"(off));
    return v;
}
static void set_fs(int sel) { __asm__ volatile ("movw %w0, %%fs" : : "r"(sel)); }

static int thread(void *a)
{
    *(uint32_t *)a = by_fs(0);          /* (its fs register is the parent's; the segment behind it its own) */
    return 0;
}

static void on_sig(int s, siginfo_t *i, void *c)
{
    (void)s; (void)i;
    ucontext_t *u = c;
    u->uc_mcontext.gregs[REG_GS] = 0x60;                /* the kernel's code segment */
    u->uc_mcontext.gregs[REG_FS] = 0xFFF8;              /* past the table */
    u->uc_mcontext.gregs[REG_ES] = 0x80;                /* the task segment */
    u->uc_mcontext.gregs[REG_CS] = 0x60;
    u->uc_mcontext.gregs[REG_SS] = 0x68;
    u->uc_mcontext.gregs[REG_EFL] |= 0x27000;           /* VM, NT, IOPL 3 */
}
static void bad_return(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sig;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, 0);
    int tls;
    __asm__ volatile ("movw %%gs, %w0" : "=r"(tls));
    call(SYS_kill, getpid(), SIGUSR1, 0, 0, 0);
    uint32_t cs, ss, fl, gs, fs;        /* (no C library before gs is back) */
    __asm__ volatile ("movl %%cs, %0; movl %%ss, %1; pushfl; popl %2; movl %%gs, %3; movl %%fs, %4"
                      : "=r"(cs), "=r"(ss), "=m"(fl), "=r"(gs), "=r"(fs));
    __asm__ volatile ("movw %w0, %%gs; pushl %%ds; popl %%es" : : "r"(tls));
    if ((cs & 3) != 3 || (ss & 3) != 3 || (fl & 0x23000) || (gs & 0xFFFF) || (fs & 0xFFFF))
        call(SYS_exit_group, 1, 0, 0, 0, 0);
}

static void nt_flag(void)
{
    __asm__ volatile ("pushfl; orl $0x4000, (%%esp); popfl" : : : "cc");
    for (int i = 0; i < 1000; i++)
        call(SYS_getppid, 0, 0, 0, 0, 0);
    call(SYS_sched_yield, 0, 0, 0, 0, 0);
    call(SYS_exit_group, 0, 0, 0, 0, 0);
}
static void no_stack(void) { __asm__ volatile ("xorl %%esp, %%esp; movl $20, %%eax; int $0x80; pushl $1" : : : "eax", "memory"); }
static void kernel_stack(void) { __asm__ volatile ("movl $0xFC100000, %%esp; movl $20, %%eax; int $0x80; pushl $1" : : : "eax", "memory"); }
static void gate(void) { __asm__ volatile ("int $0x30"); }              /* (a message between CPUs, asked by a program) */
static void sysenter(void) { __asm__ volatile ("movl %%esp, %%ebp; sysenter" : : : "eax", "ecx", "edx", "memory"); }
static void far_call(void) { __asm__ volatile ("lcall $0x83, $0"); }
static void null_ds(void)
{
    __asm__ volatile ("pushl %%ds; xorl %%eax, %%eax; movw %%ax, %%ds; movw %%ax, %%es; movl $20, %%eax; int $0x80;"
                      "popl %%ds; pushl %%ds; popl %%es" : : : "eax", "memory");
}
static void direction(void)
{
    char b[32] = "";
    __asm__ volatile ("std");
    long r = call(SYS_getcwd, (long)b, sizeof b, 0, 0, 0);
    __asm__ volatile ("cld");
    if (r < 2 || b[0] != '/')
        _exit(1);
}
/* a segment taken away while a register has it: the register is empty at the
   next way out, no fault of the kernel's */
static void gone_segment(void)
{
    set_fs(slot * 8 + 3);
    struct user_desc u;
    memset(&u, 0, sizeof u);
    u.entry_number = slot;
    u.read_exec_only = u.seg_not_present = 1;
    if (call(SYS_set_thread_area, (long)&u, 0, 0, 0, 0) != 0)
        _exit(1);
    int fs;
    __asm__ volatile ("movl %%fs, %0" : "=r"(fs));
    if (fs & 0xFFFF)
        _exit(2);
    by_fs(0);                           /* (SIGSEGV) */
}

int main(void)
{
    /* the first mmap: its arguments in memory, the offset in bytes */
    uint32_t w[6] = { 0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, (uint32_t)-1, 0 };
    char *m = (char *)call(90, (long)w, 0, 0, 0, 0);
    check("mmap(90)", (unsigned long)m < 0x80000000UL && m);
    if (bad)
        return 1;
    m[8191] = 1;
    w[5] = 100;
    check("mmap(90): an offset within a page", call(90, (long)w, 0, 0, 0, 0) == -EINVAL);
    check("mmap(90): EFAULT", call(90, 16, 0, 0, 0, 0) == -EFAULT);

    /* socketcall */
    int sv[2] = { -1, -1 };
    uint32_t sp[4] = { AF_UNIX, SOCK_STREAM, 0, (uint32_t)(uintptr_t)sv };
    check("socketcall: socketpair", call(SYS_socketcall, 8, (long)sp, 0, 0, 0) == 0 && sv[1] > sv[0]);
    uint32_t sn[4] = { (uint32_t)sv[0], (uint32_t)(uintptr_t)"hey", 4, 0 };
    check("socketcall: send", call(SYS_socketcall, 9, (long)sn, 0, 0, 0) == 4);
    char b[8] = "";
    uint32_t rc[4] = { (uint32_t)sv[1], (uint32_t)(uintptr_t)b, 8, 0 };
    check("socketcall: recv", call(SYS_socketcall, 10, (long)rc, 0, 0, 0) == 4 && !strcmp(b, "hey"));
    check("socketcall: 0, 21, EFAULT", call(SYS_socketcall, 0, (long)rc, 0, 0, 0) == -EINVAL &&
          call(SYS_socketcall, 21, (long)rc, 0, 0, 0) == -EINVAL && call(SYS_socketcall, 1, 16, 0, 0, 0) == -EFAULT);

    /* TLS segments */
    struct user_desc u = desc(-1, (uint32_t)(uintptr_t)area, 0xFFFFF);
    check("set_thread_area(-1)", call(SYS_set_thread_area, (long)&u, 0, 0, 0, 0) == 0 && u.entry_number >= 6 && u.entry_number <= 8);
    slot = (int)u.entry_number;
    set_fs(slot * 8 + 3);
    check("fs:0, fs:4", by_fs(0) == 0x12345678 && by_fs(4) == 0x9ABCDEF0);
    struct user_desc g;
    memset(&g, 0, sizeof g);
    g.entry_number = (unsigned)slot;
    check("get_thread_area", call(SYS_get_thread_area, (long)&g, 0, 0, 0, 0) == 0 && g.base_addr == u.base_addr &&
          g.limit == 0xFFFFF && g.seg_32bit && g.limit_in_pages && g.useable && !g.seg_not_present && !g.read_exec_only && !g.contents);
    for (int i = 0; i < 100; i++)       /* kept over a switch to others */
        call(SYS_sched_yield, 0, 0, 0, 0, 0);
    check("fs kept", by_fs(4) == 0x9ABCDEF0);
    static uint32_t other[16] = { 777 };
    uint32_t seen = 0;
    struct user_desc t = desc(slot, (uint32_t)(uintptr_t)other, 0xFFFFF);
    char *stk = malloc(65536);
    int tid = clone(thread, stk + 65536, CLONE_VM | CLONE_SETTLS | SIGCHLD, &seen, 0, &t), st;
    check("clone with a segment", tid > 0 && waitpid(tid, &st, 0) == tid && fine(st) && seen == 777);
    check("the parent's stays", by_fs(0) == 0x12345678);
    struct user_desc c = desc(slot, 0, 0xFFFFF);
    c.contents = 2;
    check("a code segment refused", call(SYS_set_thread_area, (long)&c, 0, 0, 0, 0) == -EINVAL);
    c = desc(slot, 0, 0xFFFFF);
    c.seg_32bit = 0;
    check("a 16-bit segment refused", call(SYS_set_thread_area, (long)&c, 0, 0, 0, 0) == -EINVAL);
    c = desc(12, 0, 0xFFFFF);
    check("the kernel's entry refused", call(SYS_set_thread_area, (long)&c, 0, 0, 0, 0) == -EINVAL);
    c = desc(3, 0, 0xFFFFF);
    check("entry 3 refused", call(SYS_set_thread_area, (long)&c, 0, 0, 0, 0) == -EINVAL);
    check("clone: a bad segment", call(SYS_clone, CLONE_SETTLS | SIGCHLD, 0, 0, (long)&c, 0) == -EINVAL);
    check("iopl, ioperm", call(SYS_iopl, 3, 0, 0, 0, 0) == -EPERM && call(SYS_ioperm, 0, 1, 1, 0, 0) == -EPERM);

    /* the worst a program can leave in its registers */
    check("a segment taken away", died(child(gone_segment), SIGSEGV));
    check("sigreturn with the kernel's segments", fine(child(bad_return)));
    check("NT set", fine(child(nt_flag)));
    check("no stack", died(child(no_stack), SIGSEGV));
    check("the kernel's stack", died(child(kernel_stack), SIGSEGV));
    check("another gate", died(child(gate), SIGSEGV));
    st = child(sysenter);
    check("sysenter", died(st, SIGSEGV) || died(st, SIGILL));
    check("a far call to the task", died(child(far_call), SIGSEGV));
    check("no ds, es", fine(child(null_ds)));
    check("DF set", fine(child(direction)));

    /* a tracer cannot give the kernel's segments either */
    pid_t p = fork();
    if (p == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        raise(SIGSTOP);
        _exit(0);
    }
    waitpid(p, &st, 0);
    struct user_regs_struct r, r2;
    check("getregs", ptrace(PTRACE_GETREGS, p, 0, &r) == 0 && r.xcs == 0x73 && r.xss == 0x7B);
    r2 = r;
    r2.xcs = 0x60;
    check("setregs cs", ptrace(PTRACE_SETREGS, p, 0, &r2) == -1);
    r2 = r;
    r2.xds = 0x68;
    check("setregs ds", ptrace(PTRACE_SETREGS, p, 0, &r2) == -1);
    r2 = r;
    r2.eflags |= 0x23000;               /* VM, IOPL */
    ptrace(PTRACE_SETREGS, p, 0, &r2);
    ptrace(PTRACE_GETREGS, p, 0, &r2);
    check("setregs eflags", !(r2.eflags & 0x23000));
    ptrace(PTRACE_CONT, p, 0, 0);
    waitpid(p, &st, 0);
    check("the traced one ends", fine(st));
    if (!bad)
        printf("i386test: ok\n");
    return bad;
}
