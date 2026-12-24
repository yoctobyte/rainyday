/* Rainyday s390x: the stack protector's canary (ticket 0030; see
   arch/x86_64/canary.c). The compiler's code looks for it 0x28 bytes past the
   thread pointer, access registers 0 and 1, which every entry into the
   kernel sets to the kernel's own (struct lowcore's guard). boot.S makes it before
   kmain. This file is built without the protector (arch.mk): its own
   frame is open while the guard changes. */
#include <stdint.h>
#include "../../panic.h"

uint64_t __stack_chk_guard;

int arch_random_word(uint64_t *v);      /* cpuinfo.c */
void stack_canary_init(void);

void stack_canary_init(void)
{
    uint64_t t, r = 0;
    __asm__ volatile ("stckf %0" : "=Q"(t) : : "cc");
    uint64_t g = (t ^ t << 32) * 0x9E3779B97F4A7C15ull;
    g ^= g >> 29;
    if (arch_random_word(&r))
        g ^= r;
    g &= 0x00FFFFFFFFFFFFFFull;         /* a zero first byte: a string copy stops at it */
    __stack_chk_guard = g ? g : 0x00DEADBEEFC0FFEEull;
}

void __stack_chk_fail(void);
void __stack_chk_fail(void)
{
    panic("stack smashed (a kernel stack buffer overflowed)");
}
