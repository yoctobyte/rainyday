/* Rainyday: SYSCALL from 32-bit code (a far jump to the 32-bit user code
   segment, 0x23). Intel CPUs refuse it (#UD: SIGILL); AMD's, and QEMU's
   TCG, enter the kernel at MSR_CSTAR, which was never set (the second
   audit's H1: ring 0 at address 0, on the user's stack). Now -ENOSYS comes
   back in eax. On a 32-bit stack in low memory (the program's own data), then back to
   64-bit code. Prints "syscall32test: ok" (and which way it went). */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static sigjmp_buf back;
static volatile uint64_t saved_rsp;     /* (in the program's data: below 4 GiB) */
static volatile uint32_t result = 0x12345678;
static char stack[65536] __attribute__((aligned(16)));   /* (a static program's: below 4 GiB) */

static void on_ill(int sig)
{
    (void)sig;
    siglongjmp(back, 1);
}

int main(void)
{
    if ((uint64_t)stack >> 32) {
        printf("syscall32test: FAIL no low stack\n");
        return 1;
    }
    uint64_t top = (uint64_t)stack + 65536 - 16;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_ill;
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGSEGV, &sa, 0);
    if (sigsetjmp(back, 1)) {
        printf("syscall32test: ok (refused: #UD, as Intel)\n");
        return 0;
    }
    __asm__ volatile(
        "movq %%rsp, saved_rsp(%%rip)\n\t"
        "movq %0, %%rsp\n\t"
        "pushq $0x23\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        ".code32\n"
        "1:\n\t"
        "movl $20, %%eax\n\t"           /* (any number: none is served) */
        "syscall\n\t"
        "movl %%eax, result\n\t"
        "pushl $0x33\n\t"
        "pushl $2f\n\t"
        "lret\n\t"
        ".code64\n"
        "2:\n\t"
        "movq saved_rsp(%%rip), %%rsp\n\t"
        :
        : "r"(top)
        : "rax", "rcx", "r11", "memory");
    if (result == (uint32_t)-38) {
        printf("syscall32test: ok (-ENOSYS, as AMD)\n");
        return 0;
    }
    printf("syscall32test: FAIL eax %#x\n", result);
    return 1;
}
