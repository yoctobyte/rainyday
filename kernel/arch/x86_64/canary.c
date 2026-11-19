/* Rainyday x86-64: the stack protector's canary (ticket 0030). The gcc
 * build compiles the kernel with -fstack-protector-strong and gcc's global
 * guard (there is no per-CPU %fs to keep it in): a function with a local
 * array keeps a copy of __stack_chk_guard below its return address and
 * calls __stack_chk_fail if it changed on the way out. So an overflow of
 * a stack buffer stops the kernel instead of returning where the bytes
 * say. boot.S sets the guard before kmain, from the CPU's random source
 * and the time stamp counter: before it, nothing that could return has a
 * frame open. This file itself is built without the protector (arch.mk):
 * its own frame is open while the guard changes. pxx has no stack
 * protector yet; there the guard is set and never read. */
#include <stdint.h>
#include "../../panic.h"

uint64_t __stack_chk_guard;

int arch_random_word(uint64_t *v);      /* cpuinfo.c */

void stack_canary_init(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t r = 0, g = ((uint64_t)hi << 32 | lo) * 0x9E3779B97F4A7C15ull;
    if (arch_random_word(&r))
        g ^= r;
    g &= ~(uint64_t)0xFF;               /* a zero low byte: a string copy stops at it */
    __stack_chk_guard = g ? g : 0xDEADBEEFC0FFEE00ull;
}

void __stack_chk_fail(void)
{
    panic("stack smashed (a kernel stack buffer overflowed)");
}
