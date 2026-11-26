/* user_range (kernel/uaccess.c): 1 exactly when every byte of [va, va + n)
   is below USER_TOP, and n 0 counts as in range when va is. */
#include "../../kernel/uaccess.c"

uint64_t nondet_u64(void);

void harness(void)
{
    uint64_t va = nondet_u64(), n = nondet_u64();
    int r = user_range(va, n);
    __CPROVER_assert(r == 0 || r == 1, "a truth value");
    if (n == 0)
        __CPROVER_assert(r == (va < USER_TOP), "empty: in range iff va is");
    else
        __CPROVER_assert(r == ((unsigned __int128)va + n <= USER_TOP), "every byte below USER_TOP, no wrap");
}
