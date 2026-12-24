/* Rainyday x86-64: /proc/cpuinfo, as Linux writes it, from CPUID. A feature
   is listed only when it can be used: those that need state the kernel
   saves (AVX's, AVX-512's) or a control bit it sets (FSGSBASE) only when
   it does; SMEP, SMAP when on; vmx when the firmware left VT-x enabled
   (IA32_FEATURE_CONTROL locked with VMX on, as Linux). */
#include <stdint.h>
#include <stddef.h>
#include "x86.h"
#include "tsc.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../lib/string.h"

enum { ANY, OSXSAVE, YMM, ZMM, CR4FSGS, CR4SMEP, CR4SMAP, VMXON };
enum { EAX, EBX, ECX, EDX };

struct flag {
    uint32_t leaf, sub;
    uint8_t reg, bit, needs;
    const char *name;
};

/* in Linux's order */
static const struct flag flags[] = {
    { 1, 0, EDX, 0, ANY, "fpu" },        { 1, 0, EDX, 1, ANY, "vme" },
    { 1, 0, EDX, 2, ANY, "de" },         { 1, 0, EDX, 3, ANY, "pse" },
    { 1, 0, EDX, 4, ANY, "tsc" },        { 1, 0, EDX, 5, ANY, "msr" },
    { 1, 0, EDX, 6, ANY, "pae" },        { 1, 0, EDX, 7, ANY, "mce" },
    { 1, 0, EDX, 8, ANY, "cx8" },        { 1, 0, EDX, 9, ANY, "apic" },
    { 1, 0, EDX, 11, ANY, "sep" },       { 1, 0, EDX, 12, ANY, "mtrr" },
    { 1, 0, EDX, 13, ANY, "pge" },       { 1, 0, EDX, 14, ANY, "mca" },
    { 1, 0, EDX, 15, ANY, "cmov" },      { 1, 0, EDX, 16, ANY, "pat" },
    { 1, 0, EDX, 17, ANY, "pse36" },     { 1, 0, EDX, 19, ANY, "clflush" },
    { 1, 0, EDX, 21, ANY, "dts" },       { 1, 0, EDX, 22, ANY, "acpi" },
    { 1, 0, EDX, 23, ANY, "mmx" },       { 1, 0, EDX, 24, ANY, "fxsr" },
    { 1, 0, EDX, 25, ANY, "sse" },       { 1, 0, EDX, 26, ANY, "sse2" },
    { 1, 0, EDX, 27, ANY, "ss" },        { 1, 0, EDX, 28, ANY, "ht" },
    { 1, 0, EDX, 29, ANY, "tm" },        { 1, 0, EDX, 31, ANY, "pbe" },
    { 0x80000001, 0, EDX, 11, ANY, "syscall" }, { 0x80000001, 0, EDX, 20, ANY, "nx" },
    { 0x80000001, 0, EDX, 22, ANY, "mmxext" },  { 0x80000001, 0, EDX, 26, ANY, "pdpe1gb" },
    { 0x80000001, 0, EDX, 27, ANY, "rdtscp" },  { 0x80000001, 0, EDX, 29, ANY, "lm" },
    { 1, 0, ECX, 0, ANY, "pni" },        { 1, 0, ECX, 1, ANY, "pclmulqdq" },
    { 1, 0, ECX, 2, ANY, "dtes64" },     { 1, 0, ECX, 3, ANY, "monitor" },
    { 1, 0, ECX, 4, ANY, "ds_cpl" },     { 1, 0, ECX, 5, VMXON, "vmx" },
    { 1, 0, ECX, 6, ANY, "smx" },        { 1, 0, ECX, 7, ANY, "est" },
    { 1, 0, ECX, 8, ANY, "tm2" },        { 1, 0, ECX, 9, ANY, "ssse3" },
    { 1, 0, ECX, 11, ANY, "sdbg" },
    { 1, 0, ECX, 12, YMM, "fma" },       { 1, 0, ECX, 13, ANY, "cx16" },
    { 1, 0, ECX, 14, ANY, "xtpr" },      { 1, 0, ECX, 15, ANY, "pdcm" },
    { 1, 0, ECX, 17, ANY, "pcid" },      { 1, 0, ECX, 18, ANY, "dca" },      { 1, 0, ECX, 19, ANY, "sse4_1" },
    { 1, 0, ECX, 20, ANY, "sse4_2" },    { 1, 0, ECX, 21, ANY, "x2apic" },
    { 1, 0, ECX, 22, ANY, "movbe" },     { 1, 0, ECX, 23, ANY, "popcnt" },
    { 1, 0, ECX, 24, ANY, "tsc_deadline_timer" }, { 1, 0, ECX, 25, ANY, "aes" },
    { 1, 0, ECX, 26, OSXSAVE, "xsave" }, { 1, 0, ECX, 28, YMM, "avx" },
    { 1, 0, ECX, 29, YMM, "f16c" },      { 1, 0, ECX, 30, ANY, "rdrand" },
    { 1, 0, ECX, 31, ANY, "hypervisor" },
    { 0x80000001, 0, ECX, 0, ANY, "lahf_lm" },  { 0x80000001, 0, ECX, 5, ANY, "abm" },
    { 0x80000001, 0, ECX, 6, ANY, "sse4a" },    { 0x80000001, 0, ECX, 8, ANY, "3dnowprefetch" },
    { 7, 0, EBX, 0, CR4FSGS, "fsgsbase" },   { 7, 0, EBX, 1, ANY, "tsc_adjust" },
    { 7, 0, EBX, 3, ANY, "bmi1" },            { 7, 0, EBX, 4, ANY, "hle" },
    { 7, 0, EBX, 5, YMM, "avx2" },            { 7, 0, EBX, 7, CR4SMEP, "smep" },
    { 7, 0, EBX, 8, ANY, "bmi2" },
    { 7, 0, EBX, 9, ANY, "erms" },            { 7, 0, EBX, 10, ANY, "invpcid" },
    { 7, 0, EBX, 11, ANY, "rtm" },            { 7, 0, EBX, 14, ANY, "mpx" },
    { 7, 0, EBX, 16, ZMM, "avx512f" },        { 7, 0, EBX, 17, ZMM, "avx512dq" },
    { 7, 0, EBX, 18, ANY, "rdseed" },         { 7, 0, EBX, 19, ANY, "adx" },
    { 7, 0, EBX, 20, CR4SMAP, "smap" },
    { 7, 0, EBX, 21, ZMM, "avx512ifma" },     { 7, 0, EBX, 23, ANY, "clflushopt" },
    { 7, 0, EBX, 24, ANY, "clwb" },           { 7, 0, EBX, 28, ZMM, "avx512cd" },
    { 7, 0, EBX, 29, ANY, "sha_ni" },         { 7, 0, EBX, 30, ZMM, "avx512bw" },
    { 7, 0, EBX, 31, ZMM, "avx512vl" },
    { 0xD, 1, EAX, 0, OSXSAVE, "xsaveopt" },  { 0xD, 1, EAX, 1, OSXSAVE, "xsavec" },
    { 0xD, 1, EAX, 2, OSXSAVE, "xgetbv1" },
    { 7, 0, ECX, 1, ZMM, "avx512vbmi" },      { 7, 0, ECX, 6, ZMM, "avx512_vbmi2" },
    { 7, 0, ECX, 8, ANY, "gfni" },            { 7, 0, ECX, 9, YMM, "vaes" },
    { 7, 0, ECX, 10, YMM, "vpclmulqdq" },     { 7, 0, ECX, 11, ZMM, "avx512_vnni" },
    { 7, 0, ECX, 12, ZMM, "avx512_bitalg" },  { 7, 0, ECX, 14, ZMM, "avx512_vpopcntdq" },
    { 7, 0, ECX, 22, ANY, "rdpid" },
    { 7, 0, EDX, 4, ANY, "fsrm" },            { 7, 0, EDX, 14, ANY, "serialize" },
};

#define APPEND(...)                                                          \
    do {                                                                     \
        if (len < (long)n)                                                   \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__);       \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint32_t r[4], max, maxext;
    cpuid(0, 0, r);
    max = r[0];
    char vendor[13];
    memcpy(vendor, &r[1], 4);
    memcpy(vendor + 4, &r[3], 4);
    memcpy(vendor + 8, &r[2], 4);
    vendor[12] = 0;
    cpuid(0x80000000, 0, r);
    maxext = r[0];
    char brand[49] = "";
    if (maxext >= 0x80000004) {
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, 0, r);
            memcpy(brand + 16 * i, r, 16);
        }
        brand[48] = 0;
    }
    const char *model_name = brand;
    while (*model_name == ' ')
        model_name++;
    cpuid(1, 0, r);
    uint32_t sig = r[0], clflush = ((r[1] >> 8) & 0xFF) * 8;
    uint32_t family = (sig >> 8) & 0xF, model = (sig >> 4) & 0xF, stepping = sig & 0xF;
    if (family == 0xF)
        family += (sig >> 20) & 0xFF;
    if (family >= 6)
        model |= ((sig >> 16) & 0xF) << 4;
    uint32_t addr_phys = 36, addr_virt = 48;
    if (maxext >= 0x80000008) {
        cpuid(0x80000008, 0, r);
        addr_phys = r[0] & 0xFF;
        addr_virt = (r[0] >> 8) & 0xFF;
    }

    /* what the kernel has turned on */
    uint64_t cr4 = read_cr4(), xcr0 = 0;
    int osxsave = (cr4 >> 18) & 1;
    if (osxsave)
        xcr0 = xgetbv(0);
    int ymm = osxsave && (xcr0 & 6) == 6;
    int zmm = ymm && (xcr0 & 0xE0) == 0xE0;

    uint64_t hz = tsc_rate();
    uint64_t khz = hz / 1000;
    for (int cpu = 0; cpu < MAXCPU; cpu++) {    /* (the CPUs are alike: one CPUID speaks for all) */
    if (!cpus[cpu].online)
        continue;
    APPEND("processor\t: %d\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\n", cpu, vendor, family, model);
    APPEND("model name\t: %s\nstepping\t: %u\n", model_name[0] ? model_name : "unknown", stepping);
    APPEND("cpu MHz\t\t: %llu.%03llu\n", khz / 1000, khz % 1000);
    APPEND("physical id\t: 0\nsiblings\t: %d\ncore id\t\t: %d\ncpu cores\t: %d\n", ncpu, cpu, ncpu);
    APPEND("apicid\t\t: %u\ninitial apicid\t: %u\nfpu\t\t: yes\nfpu_exception\t: yes\n",
           cpus[cpu].apic_id, cpus[cpu].apic_id);
    APPEND("cpuid level\t: %u\nwp\t\t: yes\nflags\t\t:", max);
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++) {
        const struct flag *f = &flags[i];
        if ((f->leaf < 0x80000000 && f->leaf > max) || (f->leaf >= 0x80000000 && f->leaf > maxext))
            continue;
        cpuid(f->leaf, f->sub, r);
        if (!((r[f->reg] >> f->bit) & 1))
            continue;
        if ((f->needs == OSXSAVE && !osxsave) || (f->needs == YMM && !ymm) ||
            (f->needs == ZMM && !zmm) || (f->needs == CR4FSGS && !((cr4 >> 16) & 1)) ||
            (f->needs == CR4SMEP && !((cr4 >> 20) & 1)) || (f->needs == CR4SMAP && !((cr4 >> 21) & 1)) ||
            (f->needs == VMXON && (rdmsr(0x3a) & 5) != 5))     /* (as Linux: not when the firmware locked it off) */
            continue;
        APPEND(" %s", f->name);
    }
    APPEND("\nbugs\t\t:\nbogomips\t: %llu.%02llu\n", khz * 2 / 1000, khz * 2 / 10 % 100);
    APPEND("clflush size\t: %u\ncache_alignment\t: %u\n", clflush, clflush);
    APPEND("address sizes\t: %u bits physical, %u bits virtual\npower management:\n\n", addr_phys,
           addr_virt);
    }
    return len < (long)n ? len : (long)n;
}

/* AT_HWCAP: CPUID 1's EDX, as Linux gives it on x86 */
uint64_t arch_hwcap(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    return r[3];
}

/* a word of the CPU's own randomness: RDSEED (straight from the entropy
   source) where there is one, else RDRAND; 0: neither, or it ran dry */
int arch_random_word(uint64_t *v)
{
    static int have = -1;               /* 2: rdseed, 1: rdrand, 0: none */
    if (have < 0) {
        uint32_t r[4];
        cpuid(0, 0, r);
        uint32_t max = r[0];
        cpuid(1, 0, r);
        have = (r[2] >> 30) & 1;
        if (max >= 7) {
            cpuid(7, 0, r);
            if ((r[1] >> 18) & 1)
                have = 2;
        }
    }
    uint64_t got = 0;
    unsigned bits = 0;                  /* (32 at a time on i686) */
    for (int tries = 0; tries < 10 && have; tries++) {
        unsigned char ok = 0;
        unsigned long x = 0;
        if (have == 2)
            __asm__ volatile("rdseed %0; setc %1" : "=r"(x), "=q"(ok) : : "cc");
        else
            __asm__ volatile("rdrand %0; setc %1" : "=r"(x), "=q"(ok) : : "cc");
        if (ok) {
            got |= (uint64_t)x << bits;
            bits += 8 * sizeof x;
            if (bits >= 64) {
                *v = got;
                return 1;
            }
        }
    }
    return 0;
}

/* the speculative-execution flaws this CPU has (sysfs's
   devices/system/cpu/vulnerabilities): by its vendor and, on Intel, the
   IA32_ARCH_CAPABILITIES bits that say a flaw is not there (RDCL_NO:
   Meltdown and L1TF; SSB_NO; MDS_NO). What is mitigated says how, as
   Linux's text; the rest is "Vulnerable", said at boot too (0163) */
#define MSR_ARCH_CAPABILITIES 0x10A
const char *cpu_vulnerability(const char *name)
{
    static int known;
    static int intel, amd, other;
    static uint64_t caps;
    if (!known) {
        uint32_t r[4];
        known = 1;
        cpuid(0, 0, r);
        uint32_t maxleaf = r[0];
        intel = r[1] == 0x756E6547 && r[3] == 0x49656E69 && r[2] == 0x6C65746E;    /* GenuineIntel */
        amd = (r[1] == 0x68747541 && r[3] == 0x69746E65 && r[2] == 0x444D4163) ||   /* AuthenticAMD */
              (r[1] == 0x6F677948 && r[3] == 0x6E65476E && r[2] == 0x656E6975);     /* HygonGenuine */
        other = !intel && !amd;
        if (intel && maxleaf >= 7) {
            cpuid(7, 0, r);
            if (r[3] & (1u << 29))      /* (the MSR is there) */
                caps = rdmsr(MSR_ARCH_CAPABILITIES);
        }
    }
    static const char vuln[] = "Vulnerable", none[] = "Not affected";
    const char *done = cpu_mitigation(name);
    if (other)
        return 0;                       /* (another vendor, or an emulator's own: not known) */
    if (!strcmp(name, "spectre_v1"))
        return done ? done : vuln;
    if (!strcmp(name, "spectre_v2"))
        return done ? done : vuln;
    if (!strcmp(name, "spec_store_bypass"))
        return intel && (caps & (1u << 4)) ? none : vuln;
    if (!strcmp(name, "meltdown"))
        return amd || (caps & 1) ? none : done ? done : vuln;
    if (!strcmp(name, "l1tf"))
        return amd || (caps & 1) ? none : vuln;
    if (!strcmp(name, "mds"))
        return amd || (caps & (1u << 5)) ? none : done ? done : vuln;
    return 0;
}
