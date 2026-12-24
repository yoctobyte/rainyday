/* Rainyday riscv32: RAM into the direct map, for arch/common/vm.c, whose
   other half here is riscv64's vm.c. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../kprintf.h"
#include "pt.h"

/* in 4 MiB pieces (a partly covered one too: the ends of RAM), over what
   boot.S put there; what is out of its reach is no RAM to anyone after this */
void vm_map_ram(void)
{
    const uint64_t MB4 = 4ULL << 20, top = RAM_BASE + DIRECT_MAP_SIZE;
    uint64_t lost = 0;
    int k = 0;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len, was = hi - lo;
        if (lo < RAM_BASE)
            lo = RAM_BASE;
        if (hi > top)
            hi = top;
        lost += lo < hi ? was - (hi - lo) : was;
        if (lo >= hi)
            continue;
        boot.mmap[k].addr = lo;
        boot.mmap[k].len = hi - lo;
        boot.mmap[k++].type = boot.mmap[i].type;
        for (uint64_t a = lo & ~(MB4 - 1); a < hi; a += MB4)
            boot_pgd[(uint32_t)(a + DIRECT_MAP) >> 22] = pt_leaf(a, PTE_W | PTE_NX, 0);
    }
    boot.nmmap = k;
    tlb_all();
    if (lost)
        kprintf("rainyday: %llu MiB of RAM out of a 32-bit kernel's reach, not used\n", (unsigned long long)lost >> 20);
}

uint64_t arch_direct_map(uint64_t top) { return top; }  /* (vm_map_ram did it) */
