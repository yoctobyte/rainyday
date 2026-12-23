/* wow64test (0201): the kernel side of 32-bit Windows programs under
   WoW64, on x86-64.
   - compat mode: a far return to CS 0x23 runs 32-bit code; a fault there
     (ud2, a bad read) reaches the handler with CS 0x23 in its frame, and
     sigreturn goes back into compat mode;
   - set_thread_area / get_thread_area (205, 211): a slot picked, its
     descriptor read back, fs loaded from it reads %fs:0, kept across
     switches and into a child; code segments, Linux's slot 12 and a fourth
     slot refused; a slot cleared;
   - MAP_32BIT in 1..2 GiB; a hint under 4 GiB honoured. */
#define _GNU_SOURCE
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef MAP_32BIT
#define MAP_32BIT 0x40
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("wow64test: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

struct udesc {
    uint32_t entry_number, base_addr, limit;
    uint32_t seg_32bit:1, contents:2, read_exec_only:1, limit_in_pages:1, seg_not_present:1, useable:1, lm:1;
};

static uint8_t *low;                    /* a page under 2 GiB: the 32-bit code */
static uint8_t *lowstack;               /* and one for its stack */
static sigjmp_buf back;
static int stage;
static uint16_t seen_cs[3];
static uint64_t seen_rip[3];

static void on_fault(int sig, siginfo_t *si, void *ucv)
{
    (void)si;
    ucontext_t *uc = ucv;
    uint16_t cs = (uint16_t)uc->uc_mcontext.gregs[REG_CSGSFS];
    if (stage < 3) {
        seen_cs[stage] = cs;
        seen_rip[stage] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    }
    stage++;
    if (stage == 1 && sig == SIGILL) {
        uc->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)(low + 16);    /* back in compat mode: the bad read */
        return;
    }
    siglongjmp(back, 1);
}

static void compat_test(void)
{
    /* 0: ud2; 16: mov eax, [0] (a fault at address 0) */
    memset(low, 0x90, 64);
    low[0] = 0x0f; low[1] = 0x0b;
    low[16] = 0xa1; memset(low + 17, 0, 4);
    stack_t ss = { .ss_sp = malloc(65536), .ss_size = 65536 };
    sigaltstack(&ss, 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGSEGV, &sa, 0);
    if (!sigsetjmp(back, 1)) {
        uint64_t sp = (uint64_t)(uintptr_t)(lowstack + 4096 - 64);
        __asm__ volatile ("movq %0, %%rsp\n\t"
                          "pushq $0x23\n\t"
                          "pushq %1\n\t"
                          "lretq" : : "r"(sp), "r"((uint64_t)(uintptr_t)low) : "memory");
        __builtin_unreachable();
    }
    signal(SIGILL, SIG_DFL);
    signal(SIGSEGV, SIG_DFL);
    CHECK(stage == 2, "compat mode: %d faults, not 2", stage);
    CHECK(seen_cs[0] == 0x23 && seen_rip[0] == (uint64_t)(uintptr_t)low,
          "the ud2's frame: cs %#x rip %#lx", seen_cs[0], (unsigned long)seen_rip[0]);
    CHECK(seen_cs[1] == 0x23 && seen_rip[1] == (uint64_t)(uintptr_t)(low + 16),
          "after sigreturn into compat mode: cs %#x rip %#lx", seen_cs[1], (unsigned long)seen_rip[1]);
}

static long sta(struct udesc *u) { return syscall(205, u); }
static long gta(struct udesc *u) { return syscall(211, u); }

/* fs from sel, %fs:0 read, n yields, read again, the selector read; fs
   and its base (libc's TLS) back. All in one block: no libc between. */
static void fs_probe(uint16_t sel, int n, uint32_t *v0, uint32_t *v1, uint16_t *after)
{
    unsigned long base;
    syscall(SYS_arch_prctl, 0x1003, &base);
    uint32_t a, b;
    uint16_t s;
    __asm__ volatile ("movw %w[sel], %%fs\n\t"
                      "movl %%fs:0, %%r13d\n\t"
                      "movl %[a_n], %%r12d\n"
                      "1:\n\t"
                      "movl $24, %%eax\n\t"       /* sched_yield */
                      "syscall\n\t"
                      "decl %%r12d\n\t"
                      "jnz 1b\n\t"
                      "movl %%fs:0, %%r14d\n\t"
                      "movw %%fs, %%r15w\n\t"
                      "xorl %%eax, %%eax\n\t"
                      "movw %%ax, %%fs\n\t"
                      "movl $158, %%eax\n\t"      /* arch_prctl(ARCH_SET_FS, base) */
                      "movl $0x1002, %%edi\n\t"
                      "movq %[base], %%rsi\n\t"
                      "syscall\n\t"
                      "movl %%r13d, %[a]\n\t"
                      "movl %%r14d, %[b]\n\t"
                      "movw %%r15w, %[s]"
                      : [a] "=m"(a), [b] "=m"(b), [s] "=m"(s)
                      : [sel] "r"(sel), [a_n] "m"(n), [base] "m"(base)
                      : "rax", "rcx", "rdx", "rsi", "rdi", "r11", "r12", "r13", "r14", "r15", "memory");
    *v0 = a, *v1 = b, *after = s;
}

static void tls_test(void)
{
    uint32_t *word = (uint32_t *)(low + 2048);
    *word = 0x57303634;                 /* "W064" */
    struct udesc u;
    memset(&u, 0, sizeof u);
    u.entry_number = (uint32_t)-1;
    u.base_addr = (uint32_t)(uintptr_t)word;
    u.limit = 0xFFFFF;
    u.seg_32bit = 1;
    u.limit_in_pages = 1;
    u.useable = 1;
    long r = sta(&u);
    CHECK(r == 0, "set_thread_area: %ld (errno %d)", r, errno);
    if (r)
        return;
    uint32_t e = u.entry_number;
    CHECK(e >= 12 && e < 64, "set_thread_area picked slot %u", e);
    struct udesc g;
    memset(&g, 0, sizeof g);
    g.entry_number = e;
    CHECK(gta(&g) == 0 && g.base_addr == u.base_addr && g.limit == 0xFFFFF && g.seg_32bit && g.limit_in_pages &&
          g.useable && !g.contents && !g.read_exec_only && !g.seg_not_present && !g.lm,
          "get_thread_area: base %#x limit %#x 32bit %d pages %d", g.base_addr, g.limit, g.seg_32bit, g.limit_in_pages);
    uint16_t sel = (uint16_t)((e << 3) | 3), s;
    uint32_t v0, v1;
    /* another process running meanwhile: real switches between the reads */
    pid_t spin = fork();
    if (spin == 0) {
        for (;;)
            syscall(SYS_sched_yield);
    }
    fs_probe(sel, 2000, &v0, &v1, &s);
    kill(spin, SIGKILL);
    waitpid(spin, 0, 0);
    CHECK(v0 == 0x57303634 && v1 == 0x57303634, "%%fs:0 through the slot: %#x, after switches %#x", v0, v1);
    CHECK(s == sel, "fs after switches: %#x, not %#x", s, sel);

    pid_t c = fork();
    if (c == 0) {
        struct udesc k;
        memset(&k, 0, sizeof k);
        k.entry_number = e;
        uint32_t a, b;
        uint16_t t;
        int ok = gta(&k) == 0 && k.base_addr == u.base_addr;
        fs_probe(sel, 10, &a, &b, &t);
        _exit(ok && a == 0x57303634 && b == a && t == sel ? 0 : 1);
    }
    int st = 0;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a forked child's slot: status %#x", st);

    struct udesc bad = u;
    bad.entry_number = (uint32_t)-1;
    bad.contents = 2;                   /* code */
    errno = 0;
    CHECK(sta(&bad) == -1 && errno == EINVAL, "a code segment: errno %d", errno);
    bad = u;
    bad.entry_number = 12;              /* Linux's first TLS slot: a TSS descriptor here */
    errno = 0;
    CHECK(sta(&bad) == -1 && errno == EINVAL, "slot 12: errno %d", errno);
    struct udesc more = u;
    int got = 0;
    for (int i = 0; i < 2; i++) {
        more.entry_number = (uint32_t)-1;
        got += sta(&more) == 0;
    }
    more.entry_number = (uint32_t)-1;
    errno = 0;
    CHECK(got == 2 && sta(&more) == -1 && errno == ESRCH, "a fourth slot: %d taken, errno %d", got, errno);
    struct udesc clr;
    memset(&clr, 0, sizeof clr);
    clr.entry_number = e;
    clr.read_exec_only = 1;
    clr.seg_not_present = 1;
    CHECK(sta(&clr) == 0, "clearing slot %u: errno %d", e, errno);
    more.entry_number = (uint32_t)-1;
    CHECK(sta(&more) == 0 && more.entry_number == e, "the cleared slot taken again: %u", more.entry_number);
}

static void map32_test(void)
{
    void *a = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    CHECK(a != MAP_FAILED && (uintptr_t)a >= 0x40000000UL && (uintptr_t)a + 8192 <= 0x80000000UL,
          "MAP_32BIT: %p", a);
    void *h = (void *)0x30000000UL;
    void *b = mmap(h, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(b == h, "MAP_FIXED_NOREPLACE under 4 GiB: %p", b);
    void *c = mmap((void *)0x31000000UL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(c == (void *)0x31000000UL, "a hint under 4 GiB: %p", c);
}

int main(void)
{
    low = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    lowstack = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (low == MAP_FAILED || lowstack == MAP_FAILED || (uintptr_t)low >= 0x80000000UL) {
        printf("wow64test: FAIL no memory under 2 GiB (%p)\n", (void *)low);
        return 1;
    }
    map32_test();
    tls_test();
    compat_test();
    if (!fails)
        printf("wow64test: ok\n");
    return fails != 0;
}
