/* Spectre v1 (0163): an index the user chose, checked against a table's
   size, may still be used past it while the CPU speculates beyond the
   check. array_index_nospec(i, size) is i when i < size and 0 otherwise,
   with no branch for the CPU to guess: after the check, the load uses
   the masked index. Linux's generic version (include/linux/nospec.h);
   the empty asm keeps the compiler from turning the mask back into a
   branch. */
#ifndef NOSPEC_H
#define NOSPEC_H

/* after a mask: ARM's CPUs may also guess a value, and CSDB is what ends that
   (a hint: nothing on older ones). Elsewhere arithmetic is not guessed */
#if defined __aarch64__
#define nospec_value(v) __asm__ volatile ("hint #20" : "+r"(v))
#elif defined __arm__ && __ARM_ARCH >= 7
#define nospec_value(v) __asm__ volatile (".inst 0xe320f014" : "+r"(v))
#else
#define nospec_value(v) __asm__ volatile ("" : "+r"(v))
#endif

static inline unsigned long array_index_mask_nospec(unsigned long index, unsigned long size)
{
    __asm__ ("" : "=r"(index) : "0"(index));
    unsigned long m = (unsigned long)(~(long)(index | (size - 1UL - index)) >> (sizeof(long) * 8 - 1));
    nospec_value(m);
    return m;
}

#define array_index_nospec(index, size) ((index) & array_index_mask_nospec((unsigned long)(index), (unsigned long)(size)))

#endif
