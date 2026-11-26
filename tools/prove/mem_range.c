/* user_range (kernel/syscall.c), the memory calls' range: 0 only for an
   address on a page whose length, rounded up to whole pages, ends at or
   below USER_TOP without wrapping; then *end is that end. */
#include "../../kernel/syscall.c"

uint64_t nondet_u64(void);

void harness(void)
{
    uint64_t addr = nondet_u64(), len = nondet_u64(), end = 0x1234;
    long r = user_range(addr, len, &end);
    __CPROVER_assert(r == 0 || r == -EINVAL || r == -ENOMEM, "one of three");
    if (addr & (PAGE_SIZE - 1)) {
        __CPROVER_assert(r == -EINVAL, "off a page: EINVAL");
        return;
    }
    if (r == 0) {
        __CPROVER_assert(end % PAGE_SIZE == 0, "end on a page");
        __CPROVER_assert(addr <= end && end <= USER_TOP, "within the user half");
        __CPROVER_assert(end - addr >= len && end - addr - len < PAGE_SIZE, "len rounded up to whole pages");
    } else {
        __CPROVER_assert(r == -ENOMEM && end == 0x1234, "refused: *end untouched");
        __CPROVER_assert(addr > USER_TOP || len > USER_TOP - addr, "refused only past the user half");
    }
}
