/* Spectre v1 (0163): an index the user chose, checked against a table's
   size, may still be used past it while the CPU speculates beyond the
   check. array_index_nospec(i, size) is i when i < size and 0 otherwise,
   with no branch for the CPU to guess: after the check, the load uses
   the masked index. Linux's generic version (include/linux/nospec.h);
   the empty asm keeps the compiler from turning the mask back into a
   branch. */
#ifndef NOSPEC_H
#define NOSPEC_H

static inline unsigned long array_index_mask_nospec(unsigned long index, unsigned long size)
{
    __asm__ ("" : "=r"(index) : "0"(index));
    return (unsigned long)(~(long)(index | (size - 1UL - index)) >> (sizeof(long) * 8 - 1));
}

#define array_index_nospec(index, size) ((index) & array_index_mask_nospec((unsigned long)(index), (unsigned long)(size)))

#endif
