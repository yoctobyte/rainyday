/* Rainyday i686: what arch/common/vdso32.c needs of the CPU (in the vDSO, so
   in user mode; all of it inline) */
INL uint32_t div64by(uint64_t n, uint32_t v, uint32_t *rem)
{
    uint32_t q;
    __asm__ ("divl %4" : "=a"(q), "=d"(*rem) : "0"((uint32_t)n), "1"((uint32_t)(n >> 32)), "rm"(v) : "cc");
    return q;
}

INL uint32_t vdso_here(void)
{
    uint32_t pc;
    __asm__ ("call 1f\n1:\tpopl %0" : "=r"(pc));
    return pc;
}

INL void vdso_pause(void) { __asm__ volatile ("pause"); }        /* (a no-op before the Pentium 4) */
INL void vdso_rmb(void) { __asm__ volatile ("" : : : "memory"); } /* (loads are seen in order) */

INL uint64_t vdso_counter(const volatile struct vvar *v)
{
    uint32_t lo, hi;
    if (v->mode & VDSO_LFENCE)          /* (else an older CPU: the counter as it comes, as Linux) */
        __asm__ volatile (".byte 0x0f, 0xae, 0xe8" : : : "memory");      /* lfence */
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

INL long vdso_call2(uint32_t nr, uint32_t a, uint32_t b)
{
    long r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "0"(nr), "b"(a), "c"(b) : "memory");
    return r;
}

/* a system call, its registers as for int $0x80 (all kept); where a signal
   handler returns to: the first pops its signal number (debuggers know both
   by these bytes) */
__asm__ (".pushsection .text.vdso, \"ax\"\n"
         "\t.globl vdso_syscall, vdso_sigreturn, vdso_rt_sigreturn\n"
         "\t.balign 16\n"
         "vdso_syscall:\n\tint $0x80\n\tret\n"
         "\t.balign 16\n\tnop\n"           /* (unwinders look a byte before a return address) */
         "vdso_sigreturn:\n\tpopl %eax\n\tmovl $119, %eax\n\tint $0x80\n"
         "\t.balign 16\n\tnop\n"
         "vdso_rt_sigreturn:\n\tmovl $173, %eax\n\tint $0x80\n"
         "\t.popsection");
