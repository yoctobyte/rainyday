/* Rainyday mips: what the CPU is and can: /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "mips.h"

uint32_t fpu_id(void);                  /* entry.S */

uint64_t arch_hwcap(void) { return 0; } /* (Linux's bits here: release 6, MSA, the DSP unit and other extensions) */

long arch_cpuinfo(char *buf, size_t n)
{
    static const struct { uint8_t id; const char *name; } names[] = {
        { 0x80, "4Kc" }, { 0x84, "4KEc" }, { 0x90, "4KEc" }, { 0x93, "24Kc" }, { 0x95, "34Kc" }, { 0x96, "24KEc" },
        { 0x97, "74Kc" }, { 0x9A, "1074Kc" }, { 0x9B, "M14Kc" }, { 0xA8, "P5600" },
    };
    uint32_t id = read_c0(15, 0), tlb = (read_c0(16, 1) >> 25 & 63) + 1;
    const char *name = "unknown";
    int l;
    for (unsigned i = 0; (id >> 16) == 1 && i < sizeof names / sizeof names[0]; i++)
        if (names[i].id == (id >> 8 & 0xFF))
            name = names[i].name;
    const char *model = fdt_prop(0, "model", &l);
    uint64_t base, hz;
    clock_base(&base, &hz);
    long len = ksnprintf(buf, n, "system type\t\t: %s\nmachine\t\t\t: %s\n", model ? model : "unknown", model ? model : "unknown");
#define ADD(...) (len < (long)n ? (void)(len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__)) : (void)0)
    for (int c = 0; c < MAXCPU; c++) {  /* (the CPUs taken as alike) */
        if (!cpus[c].online)
            continue;
        ADD("processor\t\t: %d\ncpu model\t\t: MIPS %s V%u.%u", c, name, (unsigned)(id >> 5 & 7), (unsigned)(id >> 2 & 7));
        if (fpu_there)
            ADD("  FPU V%u.%u", (unsigned)(fpu_id() >> 4 & 15), (unsigned)(fpu_id() & 15));
        ADD("\nBogoMIPS\t\t: %llu.%02llu\nwait instruction\t: yes\nmicrosecond timers\t: yes\n"
            "tlb_entries\t\t: %u\nisa\t\t\t: mips1 mips2 mips32r1 mips32r2\n\n",
            (unsigned long long)hz / 500000, (unsigned long long)hz / 5000 % 100, (unsigned)tlb);
    }
#undef ADD
    return len < (long)n ? len : (long)n;
}
