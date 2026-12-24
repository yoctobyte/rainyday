/* Rainyday riscv64: the stack protector's canary (ticket 0030; see
   arch/x86_64/canary.c). boot.S sets the guard before kmain, from the
   time and where the tree is: weak, as no random numbers are in reach yet. This file itself
   is built without the protector (arch.mk): its own frame is open while
   the guard changes. */
#include <stdint.h>
#include "../../panic.h"

uint64_t __stack_chk_guard;
extern uint64_t boot_dtb;               /* boot.S */

int arch_random_word(uint64_t *v);      /* cpuinfo.c */

void stack_canary_init(void)
{
    unsigned long t;
    uint64_t r = 0;
    __asm__ volatile ("rdtime %0" : "=r"(t));
    uint64_t g = (t ^ boot_dtb << 32) * 0x9E3779B97F4A7C15ull;
    g ^= g >> 29;
    if (arch_random_word(&r))
        g ^= r;
    g &= ~(uint64_t)0xFF;               /* a zero low byte: a string copy stops at it */
    __stack_chk_guard = g ? g : 0xDEADBEEFC0FFEE00ull;
}

void __stack_chk_fail(void)
{
    panic("stack smashed (a kernel stack buffer overflowed)");
}
