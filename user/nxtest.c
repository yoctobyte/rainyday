/* Rainyday: code runs only where PROT_EXEC says (ticket 0061: user pages
   had no NX bit, so any readable page was executable). A function of six
   bytes (mov eax, 42; ret) is copied to the stack, the heap, .data, and
   mappings PROT_READ, PROT_READ|PROT_WRITE, PROT_READ|PROT_EXEC,
   PROT_READ|PROT_WRITE|PROT_EXEC, mprotected to PROT_EXEC and back; each
   is called in a child, which must die of SIGSEGV or return 42 as
   expected. With personality(READ_IMPLIES_EXEC), PROT_READ|PROT_WRITE runs.
   The stack's prot in /proc/self/maps: rw-p (no PT_GNU_STACK PF_X).
   As Linux. Prints "nxtest: ok". */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __aarch64__
static const unsigned int code[] = { 0x52800540, 0xD65F03C0 };          /* mov w0, #42; ret */
#elif defined __riscv
static const unsigned int code[] = { 0x02A00513, 0x00008067 };          /* li a0, 42; ret */
#elif defined __loongarch__
static const unsigned int code[] = { 0x0280A804, 0x4C000020 };          /* li.w a0, 42; ret */
#elif defined __powerpc64__
static const unsigned int code[] = { 0x3860002A, 0x4E800020 };          /* li r3, 42; blr */
#elif defined __s390x__
static const unsigned short code[] = { 0xA729, 0x002A, 0x07FE };         /* lghi %r2, 42; br %r14 */
#elif defined __mips__
static const unsigned int code[] = { 0x2402002A, 0x03E00008, 0 };       /* li v0, 42; jr ra; nop */
#elif defined __arm__
static const unsigned int code[] = { 0xE3A0002A, 0xE12FFF1E };          /* mov r0, #42; bx lr */
#else
static const unsigned char code[] = { 0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3 };   /* mov eax, 42; ret */
#endif
static unsigned char data_buf[64] __attribute__((aligned(4))) = { 1 };
static int bad;

/* 1: it ran and returned 42; 0: SIGSEGV; -1 anything else */
static int runs(void *at, int copy)
{
    if (copy)
        memcpy(at, code, sizeof code), __builtin___clear_cache((char *)at, (char *)at + sizeof code);
    pid_t c = fork();
    if (c == 0) {
        int r = ((int (*)(void))at)();
        _exit(r == 42 ? 0 : 1);
    }
    int st;
    if (waitpid(c, &st, 0) != c)
        return -1;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        return 1;
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV)
        return 0;
    return -1;
}

static void expect(const char *where, int got, int want)
{
    if (got != want) {
        printf("nxtest: FAIL %s: %s (wanted %s)\n", where,
               got == 1 ? "ran" : got == 0 ? "SIGSEGV" : "something else", want ? "it runs" : "SIGSEGV");
        bad = 1;
    }
}

static void *map(int prot)
{
    void *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return 0;
    memcpy(p, code, sizeof code), __builtin___clear_cache((char *)p, (char *)p + sizeof code);
    if (mprotect(p, 4096, prot) < 0)
        return 0;
    return p;
}

int main(void)
{
    unsigned char stack_buf[64] __attribute__((aligned(4)));
    expect("the stack", runs(stack_buf, 1), 0);
    unsigned char *heap = malloc(64);
    expect("the heap", runs(heap, 1), 0);
    expect(".data", runs(data_buf, 1), 0);
    expect("PROT_READ", runs(map(PROT_READ), 0), 0);
    expect("PROT_READ|PROT_WRITE", runs(map(PROT_READ | PROT_WRITE), 0), 0);
    expect("PROT_READ|PROT_EXEC", runs(map(PROT_READ | PROT_EXEC), 0), 1);
    expect("PROT_READ|PROT_WRITE|PROT_EXEC", runs(map(PROT_READ | PROT_WRITE | PROT_EXEC), 0), 1);
    unsigned char *m = map(PROT_READ | PROT_EXEC);
    if (m && mprotect(m, 4096, PROT_READ | PROT_WRITE) == 0)
        expect("mprotected back to PROT_READ|PROT_WRITE", runs(m, 0), 0);
    /* copy-on-write keeps it: an executable page written after a fork */
    unsigned char *x = map(PROT_READ | PROT_WRITE | PROT_EXEC);
    if (x) {
        pid_t c = fork();
        if (c == 0) {
            x[100] = 1;                 /* (the child's own copy now) */
            _exit(((int (*)(void))x)() == 42 ? 0 : 1);
        }
        int st;
        waitpid(c, &st, 0);
        expect("PROT_EXEC, copied on a write after fork", WIFEXITED(st) && WEXITSTATUS(st) == 0, 1);
    }
    /* a 2 MiB page (where the kernel gives one), in its first MiB and in its second */
    unsigned char *big = mmap(0, 4UL << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (big != MAP_FAILED) {
        big = (unsigned char *)(((unsigned long)big + (2UL << 20) - 1) & ~((2UL << 20) - 1));
        madvise(big, 2UL << 20, MADV_HUGEPAGE);
        memset(big, 0, 2UL << 20);
        expect("a huge page", runs(big + 0x1000, 1), 0);
        expect("a huge page's second half", runs(big + 0x181000, 1), 0);
        if (mprotect(big, 2UL << 20, PROT_READ | PROT_EXEC) == 0) {
            expect("a huge page, PROT_EXEC", runs(big + 0x1000, 0), 1);
            expect("a huge page's second half, PROT_EXEC", runs(big + 0x181000, 0), 1);
        }
    }
    pid_t c = fork();
    if (c == 0) {
        personality(READ_IMPLIES_EXEC);
        _exit(runs(map(PROT_READ | PROT_WRITE), 0) == 1 ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    expect("PROT_READ|PROT_WRITE with READ_IMPLIES_EXEC", WIFEXITED(st) && WEXITSTATUS(st) == 0, 1);
    char line[256];
    FILE *f = fopen("/proc/self/maps", "r");
    int stack_ok = 0;
    while (f && fgets(line, sizeof line, f))
        if (strstr(line, "[stack]"))
            stack_ok = strstr(line, " rw-p ") != 0;
    if (!stack_ok) {
        printf("nxtest: FAIL the stack is not rw-p in /proc/self/maps\n");
        bad = 1;
    }
    if (bad)
        return 1;
    printf("nxtest: ok\n");
    return 0;
}
