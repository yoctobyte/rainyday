/* Rainyday riscv32 and mips: the 64-bit atomic operations the compiler calls for: the
   CPU has them for 32 bits only, so one lock for all. The kernel runs with
   interrupts masked: nothing on this CPU comes between. */
#include <stdint.h>
#include "asm/cpu.h"

/* (under other names in C: the compiler knows these as its own, with other types) */
uint64_t a8_load(const volatile void *p, int order) __asm__("__atomic_load_8");
void a8_store(volatile void *p, uint64_t v, int order) __asm__("__atomic_store_8");
uint64_t a8_exchange(volatile void *p, uint64_t v, int order) __asm__("__atomic_exchange_8");
uint64_t a8_add(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_add_8");
uint64_t a8_sub(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_sub_8");
_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail) __asm__("__atomic_compare_exchange_8");

static uint32_t lock;

static void take(void)
{
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_SEQ_CST))
        cpu_relax();
}

static void give(void)
{
    __atomic_store_n(&lock, 0, __ATOMIC_SEQ_CST);
}

uint64_t a8_load(const volatile void *p, int order)
{
    (void)order;
    take();
    uint64_t v = *(const volatile uint64_t *)p;
    give();
    return v;
}

uint64_t a8_exchange(volatile void *p, uint64_t v, int order)
{
    (void)order;
    take();
    uint64_t was = *(volatile uint64_t *)p;
    *(volatile uint64_t *)p = v;
    give();
    return was;
}

void a8_store(volatile void *p, uint64_t v, int order) { a8_exchange(p, v, order); }

uint64_t a8_add(volatile void *p, uint64_t v, int order)
{
    (void)order;
    take();
    uint64_t was = *(volatile uint64_t *)p;
    *(volatile uint64_t *)p = was + v;
    give();
    return was;
}

uint64_t a8_sub(volatile void *p, uint64_t v, int order) { return a8_add(p, -v, order); }

_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail)
{
    (void)ok; (void)fail;
    take();
    uint64_t was = *(volatile uint64_t *)p, want = *(uint64_t *)old;
    if (was == want)
        *(volatile uint64_t *)p = v;
    give();
    *(uint64_t *)old = was;
    return was == want;
}
