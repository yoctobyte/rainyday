/* mipsfptest: every floating-point instruction of MIPS32 release 2 (Status.FR
   = 0) on awkward numbers, in the four roundings: one digest of results and
   FCSR per instruction, which are QEMU's 24Kf's; the branches on a condition
   with something in their delay slot; exceptions a program asked for. For the
   kernel's emulation (kernel/arch/mips/fpemu.c): a 24Kc, or "nofpu". */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef __mips__
int main(void) { printf("mipsfptest: ok (not a MIPS)\n"); return 0; }
#else
static int bad;
static uint32_t h;
static void mix(uint32_t v) { h = (h ^ v) * 16777619u; h ^= h >> 13; }
static void mix2(uint64_t v) { mix((uint32_t)(v >> 32)); mix((uint32_t)v); }

/* (which quiet NaN comes out, the operand's or a new one, is the FPU's choice) */
static uint64_t uint64_t_result(uint64_t v) { return (v & ~(1ULL << 63)) > 0x7FF0000000000000 && !(v >> 51 & 1) ? 0x7FF7FFFFFFFFFFFF : v; }
static uint64_t uint32_t_result(uint32_t v) { return (v & ~(1u << 31)) > 0x7F800000 && !(v >> 22 & 1) ? 0x7FBFFFFF : v; }

static const uint64_t D[] = {
    0, 1ULL << 63, 0x3FF0000000000000, 0xBFF0000000000000, 0x4008000000000000, 0x3FB999999999999A, 0x7FF0000000000000,
    0xFFF0000000000000, 0x7FF7FFFFFFFFFFFF, 0x7FF8000000000001, 0xFFF1234567890ABC, 1, 0x800FFFFFFFFFFFFF, 0x0010000000000000,
    0x7FEFFFFFFFFFFFFF, 0xFFEFFFFFFFFFFFFF, 0x41DFFFFFFFC00000, 0xC1E0000000000000, 0x41E0000000000000, 0x3FE0000000000000,
    0xBFF8000000000000, 0x4004000000000000, 0x36A0000000000000, 0x380FFFFFFFFFFFFF, 0x47EFFFFFF0000000, 0x3FF0000010000000, 0x5FE123456789ABCD,
};
static const uint32_t S[] = {
    0, 1u << 31, 0x3F800000, 0xBF800000, 0x40400000, 0x3DCCCCCD, 0x7F800000, 0xFF800000, 0x7FBFFFFF, 0x7FC00001, 0xFF812345,
    1, 0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x4EFFFFFF, 0xCF000000, 0x4F000000, 0x3F000000, 0xBFC00000, 0x40200000,
    0x3F7FFFFF, 0x1F800001, 0x5F123456, 0x4B7FFFFF,
};
#define N(a) (int)(sizeof a / sizeof a[0])

static void fcsr(uint32_t v) { __asm__ volatile ("ctc1 %0, $31" : : "r"(v)); }
static uint32_t fcsr_get(void) { uint32_t v; __asm__ volatile ("cfc1 %0, $31" : "=r"(v)); return v; }

static int newer_nans;                 /* the FPU has IEEE 754-2008's NaNs (a P5600): other results */

static void digest(const char *name, uint32_t want)
{
    fcsr(0);
    if (h != want && !newer_nans) {
        printf("mipsfptest: %s: %#010x, not %#010x\n", name, h, want);
        bad++;
    }
    h = 2166136261u;
}

#define EACH2(T, tab, name, want, insn) do { \
    for (int rm = 0; rm < 4; rm++) for (int i = 0; i < N(tab); i++) for (int j = 0; j < N(tab); j++) { \
        T a = tab[i], b = tab[j], r = 0x1234567; \
        fcsr((uint32_t)rm); \
        __asm__ volatile (insn : "+f"(*(__typeof__(FP_##T) *)&r) : "f"(*(__typeof__(FP_##T) *)&a), "f"(*(__typeof__(FP_##T) *)&b)); \
        mix2(T##_result(r)); mix(fcsr_get()); } \
    digest(name, want); } while (0)
extern double FP_uint64_t;
extern float FP_uint32_t;
#define PAIR(op, wd, ws) \
    EACH2(uint64_t, D, op ".d", wd, op ".d %0, %1, %2"); \
    EACH2(uint32_t, S, op ".s", ws, op ".s %0, %1, %2")
#define ONE(op, wd, ws) \
    EACH2(uint64_t, D, op ".d", wd, op ".d %0, %1"); \
    EACH2(uint32_t, S, op ".s", ws, op ".s %0, %1")
#define MUL_ADD(op, wd, ws) \
    EACH2(uint64_t, D, op ".d", wd, op ".d %0, %2, %1, %2"); \
    EACH2(uint32_t, S, op ".s", ws, op ".s %0, %2, %1, %2")
/* the result in a register of the other width */
#define TO(Tr, Ta, tab, name, want, insn) do { \
    for (int rm = 0; rm < 4; rm++) for (int i = 0; i < N(tab); i++) { \
        Ta a = tab[i]; Tr r = 0x7654321; \
        fcsr((uint32_t)rm); \
        __asm__ volatile (insn : "+f"(*(__typeof__(FP_##Tr) *)&r) : "f"(*(__typeof__(FP_##Ta) *)&a)); \
        mix2(Tr##_result(r)); mix(fcsr_get()); } \
    digest(name, want); } while (0)
#define TO_W(op, wd, ws) \
    TO(uint32_t, uint64_t, D, op ".d", wd, op ".d %0, %1"); \
    TO(uint32_t, uint32_t, S, op ".s", ws, op ".s %0, %1")
#define COMPARE(cc, k, c, wd, ws) \
    EACH2(uint64_t, D, "c." c ".d", wd, "c." c ".d $fcc" #cc ", %1, %2\n\tmovt.d %0, %1, $fcc" #cc); \
    EACH2(uint32_t, S, "c." c ".s", ws, "c." c ".s $fcc" #cc ", %1, %2\n\tmovf.s %0, %1, $fcc" #cc)

static sigjmp_buf back;
static volatile int got, code;
static volatile uintptr_t where;
static void on_signal(int s, siginfo_t *si, void *u)
{
    (void)u;
    got = s, code = si->si_code, where = (uintptr_t)si->si_addr;
    siglongjmp(back, 1);
}

static void check(const char *what, uint32_t is, uint32_t want)
{
    if (is != want) {
        printf("mipsfptest: %s: %#x, not %#x\n", what, is, want);
        bad++;
    }
}

/* a branch on condition 0 (set when on), slot behind it: out in %0, %1 is 5, %2 memory, %3 10 */
#define SLOT(name, on, branch, slot, want) do { \
    uint32_t r = 7, taken = 1, m[2] = { 0x11223344, 0x99887766 }; \
    double d = 3.5; \
    fcsr(on ? 1u << 23 : 0); \
    __asm__ volatile (".set push\n\t.set noreorder\n\t" branch " 1f\n\t " slot "\n\tli %1, 0\n1:\n\t.set pop" \
                      : "+r"(r), "+r"(taken), "+f"(d) : "r"(5), "r"(m), "r"(10) : "hi", "lo", "memory"); \
    check(name, r * 2 + taken + (m[1] != 0x99887766) * 1000 + (d != 3.5) * 2000, want); } while (0)

int main(void)
{
    newer_nans = fcsr_get() >> 18 & 1;
    h = 2166136261u;
#include "mipsfptest.h"

    SLOT("bc1t, taken", 1, "bc1t", "addu %0, %3, %5", 31);
    SLOT("bc1t, not taken", 0, "bc1t", "addu %0, %3, %5", 30);
    SLOT("bc1f, taken", 0, "bc1f", "nop", 15);
    SLOT("bc1fl, not taken: no slot", 1, "bc1fl", "li %0, 1", 14);
    SLOT("bc1tl, taken", 1, "bc1tl", "li %0, 1", 3);
    SLOT("lw behind", 1, "bc1t", "lw %0, 0(%4)", 0x22446689);
    SLOT("lbu behind", 1, "bc1t", "lbu %0, 5(%4)", 0x88 * 2 + 1);
    SLOT("lb behind", 1, "bc1t", "lb %0, 5(%4)", (uint32_t)(0xFFFFFF88u * 2 + 1));
    SLOT("lwl behind", 1, "bc1t", "lwl %0, 1(%4)", 0x22334407u * 2 + 1);
    SLOT("lwr behind", 1, "bc1t", "lwr %0, 1(%4)", 0x00001122u * 2 + 1);
    SLOT("swl behind", 1, "bc1t", "swl %0, 7(%4)", 1015);
    SLOT("swr behind", 1, "bc1t", "swr %0, 4(%4)", 1015);
    SLOT("sw behind", 1, "bc1t", "sw %0, 4(%4)", 1015);
    SLOT("ext behind", 1, "bc1t", "ext %0, %5, 1, 3", 11);
    SLOT("ins behind", 1, "bc1t", "ins %0, %3, 4, 4", 0x57 * 2 + 1);
    SLOT("sll behind", 1, "bc1t", "sll %0, %3, 4", 161);
    SLOT("sra behind", 1, "bc1t", "sra %0, %5, 1", 11);
    SLOT("sltiu behind", 1, "bc1t", "sltiu %0, %3, 6", 3);
    SLOT("mul behind", 1, "bc1t", "mul %0, %3, %5", 101);
    SLOT("movz behind", 1, "bc1t", "movz %0, %3, $0", 11);
    SLOT("seb behind", 1, "bc1t", "seb %0, %5", 21);
    SLOT("clz behind", 1, "bc1t", "clz %0, %3", 59);
    SLOT("add.d behind", 1, "bc1t", "add.d %2, %2, %2", 2015);
    SLOT("mfc1 behind", 1, "bc1t", "mfc1 %0, $f30", ({ uint32_t v; __asm__ volatile ("mfc1 %0, $f30" : "=r"(v)); v * 2 + 1; }));
    SLOT("beqz with mtc1 behind", 1, "beqz $0,", "mfhc1 %0, %2", 0x400C0000u * 2 + 1);

    /* an exception asked for; one in a delay slot; a load of a page not there yet */
    struct sigaction sa = { .sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_NODEFER };
    sigaction(SIGFPE, &sa, 0);
    sigaction(SIGSEGV, &sa, 0);
    volatile double one = 1, zero = 0, r = 9;
    if (!sigsetjmp(back, 1)) {
        fcsr(1u << 10);
        r = one / zero;
        __asm__ volatile ("" : : "f"(r));
    }
    fcsr(0);
    check("1/0 with its exception on: signal", (uint32_t)got, SIGFPE);
    check("1/0: si_code", (uint32_t)code, FPE_FLTDIV);
    check("1/0: no result", r == 9, 1);
    got = 0;
    if (!sigsetjmp(back, 1)) {
        fcsr(1u << 23);
        __asm__ volatile (".set push\n\t.set noreorder\n\tbc1t 1f\n\t lw $0, 0(%0)\n1:\n\t.set pop" : : "r"(0x1234));
    }
    fcsr(0);
    check("a bad load behind bc1t: signal", (uint32_t)got, SIGSEGV);
    check("a bad load behind bc1t: address", where, 0x1234);
    uint32_t *page = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    double v = 1.5, w = 0;
    __asm__ volatile ("sdc1 %1, 4096(%2)\n\tldc1 %0, 4096(%2)" : "=f"(w) : "f"(v), "r"(page) : "memory");
    check("sdc1 to a new page", w == 1.5, 1);

    /* the registers are a process's own, over fork and switches */
    int fd[2];
    if (pipe(fd))
        return 1;
    for (int k = 0; k < 4; k++)
        if (!fork()) {
            double x = k + 1, y = 0;
            for (int i = 0; i < 3000; i++)
                y += x;
            char c = y == 3000.0 * (k + 1);
            _exit(write(fd[1], &c, 1) != 1);
        }
    for (int k = 0; k < 4; k++) {
        char c = 0;
        check("sums in four processes", read(fd[0], &c, 1) == 1 && c, 1);
    }
    char text[64];
    snprintf(text, sizeof text, "%.17g %.6f %a", 0.1, 1e6 / 3, strtod("1.7976931348623157e308", 0));
    check("printf", (uint32_t)strcmp(text, "0.10000000000000001 333333.333333 0x1.fffffffffffffp+1023"), 0);
    printf(bad ? "mipsfptest: FAIL (%d)\n" : "mipsfptest: ok\n", bad);
    return bad != 0;
}
#endif
