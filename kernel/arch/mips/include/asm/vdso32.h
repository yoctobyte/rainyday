/* Rainyday mips: what arch/common/vdso32.c needs of the CPU (in the vDSO, so
   in user mode). Inline, and compiled as position-independent (arch.mk): a
   call or a jump the compiler makes would name an address of the kernel's,
   or a table the vDSO has not. The division alone is a function, called
   relative to the program counter. */
#undef VDSO_FN
#define VDSO_FN INL
#define DIV64 INL
#include "../../../arm/div64.h"

static VDSO __attribute__((noinline)) uint32_t vdso_div64(uint32_t hi, uint32_t lo, uint32_t v, uint32_t *rem)
{
    return div64(hi, lo, v, rem);
}

INL uint32_t div64by(uint64_t n, uint32_t v, uint32_t *rem)
{
    register uint32_t a0 __asm__("$4") = (uint32_t)(n >> 32), a1 __asm__("$5") = (uint32_t)n, a2 __asm__("$6") = v;
    register uint32_t *a3 __asm__("$7") = rem;
    register uint32_t v0 __asm__("$2");
    /* (a caller leaves 16 bytes for the arguments) */
    __asm__ volatile (".set push\n\t.set noreorder\n\taddiu $sp, $sp, -16\n\tbal vdso_div64\n\tnop\n\taddiu $sp, $sp, 16\n\t.set pop"
                      : "=r"(v0), "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3) :
                      : "$1", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "$31", "hi", "lo", "memory");
    return v0;
}

INL uint32_t vdso_here(void)
{
    uint32_t pc;
    __asm__ (".set push\n\t.set noreorder\n\tbal 1f\n\tnop\n1:\tmove %0, $ra\n\t.set pop" : "=r"(pc) : : "$31");
    return pc;
}

INL void vdso_pause(void) { __asm__ volatile ("" : : : "memory"); }
INL void vdso_rmb(void) { __asm__ volatile ("sync" : : : "memory"); }

/* Count has 32 bits, gone round in less than a minute: the ticks say about
   where it is (to a second), and it is the nearest such number to that */
INL uint64_t vdso_counter(const volatile struct vvar *v)
{
    uint32_t lo, rem;
    uint64_t ns = v->ticks * (uint32_t)v->tick_ns;
    uint64_t about = v->tsc_base + (uint64_t)((uint32_t)(ns >> 32) < BILLION ? div64by(ns, BILLION, &rem) : 0) * (uint32_t)v->tsc_hz;
    __asm__ volatile (".set push\n\t.set mips32r2\n\trdhwr %0, $2\n\t.set pop" : "=r"(lo) : : "memory");
    return about + (uint64_t)(int64_t)(int32_t)(lo - (uint32_t)about);
}

INL long vdso_call2(uint32_t nr, uint32_t a, uint32_t b)
{
    register uint32_t v0 __asm__("$2") = nr, a0 __asm__("$4") = a, a1 __asm__("$5") = b, a3 __asm__("$7");
    __asm__ volatile ("syscall" : "+r"(v0), "=r"(a3) : "r"(a0), "r"(a1)
                      : "$1", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "hi", "lo", "memory");
    return a3 ? -(long)v0 : (long)v0;
}

/* where a signal's handler returns to: these two and nothing between, by
   which debuggers and unwinders know a signal's frame */
#define STR_(x) #x
#define STR(x) STR_(x)
__asm__ (".pushsection .text.vdso, \"ax\"\n\t.set push\n\t.set noreorder\n\tnop\n\t.globl vdso_rt_sigreturn\nvdso_rt_sigreturn:\n\t"
         "li $v0, " STR(__NR_rt_sigreturn) "\n\tsyscall\n\t.set pop\n\t.popsection");
