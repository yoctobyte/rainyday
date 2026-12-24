/* Rainyday mips: the 64-bit atomic operations the compiler calls for: plain ones,
   as there is one CPU and the kernel runs with interrupts masked. */
#include <stdint.h>

/* (under other names in C: the compiler knows these as its own, with other types) */
uint64_t a8_load(const volatile void *p, int order) __asm__("__atomic_load_8");
void a8_store(volatile void *p, uint64_t v, int order) __asm__("__atomic_store_8");
uint64_t a8_exchange(volatile void *p, uint64_t v, int order) __asm__("__atomic_exchange_8");
uint64_t a8_add(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_add_8");
uint64_t a8_sub(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_sub_8");
_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail) __asm__("__atomic_compare_exchange_8");

uint64_t a8_load(const volatile void *p, int order) { (void)order; return *(const volatile uint64_t *)p; }
void a8_store(volatile void *p, uint64_t v, int order) { (void)order; *(volatile uint64_t *)p = v; }

uint64_t a8_exchange(volatile void *p, uint64_t v, int order)
{
    uint64_t was = *(volatile uint64_t *)p;
    (void)order;
    *(volatile uint64_t *)p = v;
    return was;
}

uint64_t a8_add(volatile void *p, uint64_t v, int order) { return a8_exchange(p, *(volatile uint64_t *)p + v, order); }
uint64_t a8_sub(volatile void *p, uint64_t v, int order) { return a8_exchange(p, *(volatile uint64_t *)p - v, order); }

_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail)
{
    uint64_t was = *(volatile uint64_t *)p, want = *(uint64_t *)old;
    (void)ok; (void)fail;
    if (was == want)
        *(volatile uint64_t *)p = v;
    *(uint64_t *)old = was;
    return was == want;
}
