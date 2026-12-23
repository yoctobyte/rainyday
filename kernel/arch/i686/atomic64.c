/* Rainyday i686: the 64-bit atomic operations the compiler calls for (it has
   no inline form without the FPU's registers), by CMPXCHG8B, which every CPU
   with PAE has. */
#include <stdint.h>

/* *p = nv if it is old; what it held */
static inline uint64_t cx8(volatile void *p, uint64_t old, uint64_t nv)
{
    __asm__ volatile ("lock cmpxchg8b %1"
                      : "+A"(old), "+m"(*(volatile uint64_t *)p)
                      : "b"((uint32_t)nv), "c"((uint32_t)(nv >> 32)) : "memory", "cc");
    return old;
}

/* (under other names in C: the compiler knows these as its own, with other types) */
uint64_t a8_load(const volatile void *p, int order) __asm__("__atomic_load_8");
void a8_store(volatile void *p, uint64_t v, int order) __asm__("__atomic_store_8");
uint64_t a8_exchange(volatile void *p, uint64_t v, int order) __asm__("__atomic_exchange_8");
uint64_t a8_add(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_add_8");
uint64_t a8_sub(volatile void *p, uint64_t v, int order) __asm__("__atomic_fetch_sub_8");
_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail) __asm__("__atomic_compare_exchange_8");

uint64_t a8_load(const volatile void *p, int order)
{
    (void)order;
    return cx8((volatile void *)p, 0, 0);       /* (writes back what is there) */
}

uint64_t a8_exchange(volatile void *p, uint64_t v, int order)
{
    (void)order;
    uint64_t old = 0, seen;
    while ((seen = cx8(p, old, v)) != old)
        old = seen;
    return old;
}

void a8_store(volatile void *p, uint64_t v, int order) { a8_exchange(p, v, order); }

uint64_t a8_add(volatile void *p, uint64_t v, int order)
{
    (void)order;
    uint64_t old = 0, seen;
    while ((seen = cx8(p, old, old + v)) != old)
        old = seen;
    return old;
}

uint64_t a8_sub(volatile void *p, uint64_t v, int order) { return a8_add(p, -v, order); }

_Bool a8_cas(volatile void *p, void *old, uint64_t v, int ok, int fail)
{
    (void)ok; (void)fail;
    uint64_t want = *(uint64_t *)old, seen = cx8(p, want, v);
    *(uint64_t *)old = seen;
    return seen == want;
}
