/* Rainyday arm: the stack protector's canary (ticket 0030; see
   arch/x86_64/canary.c). boot.S sets the guard before kmain, from
   the counter alone (the CPU has no random numbers). This file itself
   is built without the protector (arch.mk): its own frame is open while
   the guard changes. */
#include <stdint.h>
#include "../../panic.h"
#include "arm.h"

unsigned long __stack_chk_guard;

void stack_canary_init(void)
{
    uint64_t g = read_cp64(1, c14) * 0x9E3779B97F4A7C15ull;     /* CNTVCT */
    g ^= g >> 32;
    g &= ~(uint64_t)0xFF;               /* a zero low byte: a string copy stops at it */
    __stack_chk_guard = (uint32_t)g ? (uint32_t)g : 0xC0FFEE00u;
}

void __stack_chk_fail(void)
{
    panic("stack smashed (a kernel stack buffer overflowed)");
}
