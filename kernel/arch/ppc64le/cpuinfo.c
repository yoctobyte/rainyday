/* Rainyday ppc64le: what the CPU is and can: /proc/cpuinfo, AT_HWCAP. By its
   version: POWER9 is the least this kernel runs on (the radix tables), the
   next ones have ISA 3.1. */
#include <stdint.h>
#include <stddef.h>
#include "asm/clock.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "ppc64.h"

int cpu_isa31;
static uint32_t pvr;

static const char *model(void)
{
    switch (pvr >> 16) {
    case 0x4E: return "POWER9";
    case 0x80: return "POWER10";
    case 0x82: return "POWER11";
    }
    return "POWER";
}

void cpuinfo_init(void)
{
    pvr = (uint32_t)spr_read(SPR_PVR);
    cpu_isa31 = pvr >> 16 >= 0x80;
    kprintf("rainyday: CPU %#x: %s\n", pvr, model());
}

/* The CPU's speculation flaws, as the hypervisor tells them
   (H_GET_CPU_CHARACTERISTICS: what the CPU can, what a kernel should do) */
#define CAN_FLUSH_ORI30   (1ULL << 61)
#define CAN_FLUSH_TRIG2   (1ULL << 60)
#define FLUSH_THREAD_ONLY (1ULL << 59)
#define CAN_BCCTR_SERIAL  (1ULL << 62)
#define NO_COUNT_CACHE    (1ULL << 56)
#define DO_SECURITY       (1ULL << 63)
#define DO_FLUSH_PR       (1ULL << 62)
#define DO_BOUNDS         (1ULL << 61)
#define CAN_BCCTR_ASSIST  (1ULL << 54)
#define DO_FLUSH_COUNT    (1ULL << 58)
#define NO_FLUSH_ENTRY    (1ULL << 56)
#define NO_FLUSH_COPY     (1ULL << 55)
static uint64_t cpu_can, cpu_should = DO_SECURITY | DO_FLUSH_PR | DO_BOUNDS;     /* (not told: the worst) */
static int no_flush, no_entry_flush, no_copy_flush, flush_ori, l1d_flush, no_v2;
int branch_flush;

_Static_assert(offsetof(struct cpu_entry, l1d_flush) == CPU_FLUSH && offsetof(struct cpu_entry, entry_flush) == CPU_FLUSH_ENTRY &&
               offsetof(struct cpu_entry, copy_flush) == CPU_FLUSH_COPY && sizeof(struct cpu_entry) == 128, "ppc64.h");

int cpu_flaws_param(const char *w)
{
    if (strcmp(w, "no_rfi_flush") == 0 || strcmp(w, "mitigations=off") == 0)
        no_flush = 1, no_v2 |= w[0] == 'm', no_entry_flush |= w[0] == 'm', no_copy_flush |= w[0] == 'm';
    else if (strcmp(w, "no_entry_flush") == 0)
        no_entry_flush = 1;
    else if (strcmp(w, "no_uaccess_flush") == 0)
        no_copy_flush = 1;
    else if (strcmp(w, "nospectre_v2") == 0)
        no_v2 = 1;
    else if (strcmp(w, "rfi_flush=ori") == 0)
        flush_ori = 1;                  /* (a test: where both ways are there) */
    else
        return 0;
    return 1;
}

static int needs_flush(void) { return (cpu_should & DO_SECURITY) && (cpu_should & DO_FLUSH_PR); }

void cpu_flaws_init(void)
{
    uint64_t r[3] = { 0, 0, 0 };
    if (hcall(H_GET_CPU_CHARACTERISTICS, 0, 0, 0, 0, r) == 0) {
        cpu_can = r[0];
        cpu_should = r[1];
    }
    int how = (cpu_can & CAN_FLUSH_TRIG2) && !(flush_ori && (cpu_can & CAN_FLUSH_ORI30)) ? 2 :
              cpu_can & CAN_FLUSH_ORI30 ? 1 : 0;
    int entry = (cpu_should & DO_SECURITY) && !(cpu_should & NO_FLUSH_ENTRY) && !no_entry_flush ? how : 0;
    int copy = (cpu_should & DO_SECURITY) && !(cpu_should & NO_FLUSH_COPY) && !no_copy_flush ? how : 0;
    if (needs_flush() && !no_flush)
        l1d_flush = how;
    for (int c = 0; c < MAXCPU; c++) {
        cpu_entries[c].l1d_flush = (uint64_t)l1d_flush;
        cpu_entries[c].entry_flush = (uint64_t)entry;
        cpu_entries[c].copy_flush = (uint64_t)copy;
    }
    if (entry || copy)
        kprintf("rainyday: the L1 data cache is flushed%s%s%s\n", entry ? " on each entry from a program" : "", entry && copy ? "," : "",
                copy ? " after each copy from or to one" : "");
    if ((cpu_should & DO_FLUSH_COUNT) && !no_v2)
        branch_flush = cpu_can & CAN_BCCTR_ASSIST ? 1 : 2;
    if (branch_flush)
        kprintf("rainyday: the branch predictor is flushed at each change of program%s\n", branch_flush == 1 ? " (the CPU helps)" : "");
    if (l1d_flush)
        kprintf("rainyday: the L1 data cache is flushed on each return to a program (%s)\n", l1d_flush == 2 ? "TRIG2" : "ORI");
}

/* (Linux's texts) */
const char *cpu_vulnerability(const char *name)
{
    if (!strcmp(name, "meltdown") || !strcmp(name, "l1tf"))
        return !needs_flush() ? "Not affected" : !l1d_flush ? "Vulnerable" :
               cpu_can & FLUSH_THREAD_ONLY ? "Mitigation: RFI Flush, L1D private per thread" : "Mitigation: RFI Flush";
    if (!strcmp(name, "spectre_v1"))    /* (uaccess.c's masks, nospec.h) */
        return cpu_should & DO_BOUNDS ? "Mitigation: __user pointer sanitization" : "Not affected";
    if (!strcmp(name, "spectre_v2"))
        return cpu_can & NO_COUNT_CACHE ? "Mitigation: Indirect branch cache disabled" :
               cpu_can & CAN_BCCTR_SERIAL ? "Mitigation: Indirect branch serialisation (kernel only)" :
               branch_flush == 1 ? "Mitigation: Software count cache flush (hardware accelerated), Software link stack flush" :
               branch_flush ? "Mitigation: Software count cache flush, Software link stack flush" : "Vulnerable";
    if (!strcmp(name, "spec_store_bypass"))     /* (always: entry.S) */
        return "Mitigation: Kernel entry/exit barrier (eieio)";
    if (!strcmp(name, "mds"))
        return "Not affected";
    return 0;
}

/* Linux's bits (uapi/asm/cputable.h) */
uint64_t arch_hwcap(void)
{
    return 0x80000000 | 0x40000000 |            /* 32 and 64 bits */
           0x10000000 | 0x08000000 | 0x04000000 | 0x80 |        /* AltiVec, FPU, MMU, VSX */
           0x00004000 | 0x00002000 |            /* SMT, the caches in step */
           0x00001000 | 0x200 | 0x100 |         /* ISA 2.05, POWER6's, 2.06 */
           0x400 | 0x2;                         /* decimal, little-endian */
}

unsigned long arch_hwcap2(void)                 /* (not SCV, nor MMA) */
{
    return 0x80000000 | 0x20000000 | 0x08000000 | 0x04000000 | 0x02000000 |     /* ISA 2.07, DSCR, ISEL, TAR, crypto */
           0x00800000 | 0x00400000 | 0x00200000 |                               /* ISA 3.0, 128-bit floats, DARN */
           (cpu_isa31 ? 0x00040000 : 0);
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint64_t base, hz = 0;
    int l;
    clock_base(&base, &hz);
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("processor\t: %d\ncpu\t\t: %s (architected), altivec supported\nrevision\t: %u.%u (pvr %04x %04x)\n\n",
                   c, model(), pvr >> 8 & 15, pvr & 255, pvr >> 16, pvr & 0xFFFF);
    const char *m = fdt_prop(0, "model", &l);
    APPEND("timebase\t: %llu\nplatform\t: pSeries\nmodel\t\t: %s\nmachine\t\t: CHRP %s\nMMU\t\t: Radix\n",
           (unsigned long long)hz, m ? m : "", m ? m : "");
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)
{
    for (int i = 0; i < 10; i++) {
        uint64_t r;
        __asm__ volatile (".long 0x7C0105E6 | 9 << 21\n\tmr %0, 9" : "=r"(r) : : "r9");     /* DARN r9, 1 */
        if (r != ~0UL) {
            *v = r;
            return 1;
        }
    }
    return 0;
}
