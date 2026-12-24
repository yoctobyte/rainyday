/* Rainyday riscv64: what the CPU is and can, as the device tree tells it (a
   supervisor cannot ask the CPU itself): /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../uaccess.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "riscv.h"

#if __riscv_xlen == 64
#define XLEN_NAME "64"
#define MMU_NAME  "sv39"
#else
#define XLEN_NAME "32"
#define MMU_NAME  "sv32"
#endif

int has_pbmt, has_sstc, has_svvptc;
unsigned vlenb;
static uint32_t cboz;                   /* bytes a cbo.zero clears; 0: programs have none */
static int isa_node = -1;               /* the boot CPU's in the tree */
static const char *isa;                 /* "rv64imafdc_zicsr_...", the boot CPU's; 0: not told */

/* extension ext in the string: a letter after "rv64", or a name between "_"s */
static int isa_letter(char c)
{
    for (int i = 4; isa && isa[i] && isa[i] != '_'; i++)
        if (isa[i] == c || (isa[i] == 'g' && (c == 'i' || c == 'm' || c == 'a' || c == 'f' || c == 'd')))
            return 1;
    return 0;
}

int isa_has(const char *ext)
{
    size_t n = strlen(ext);
    for (const char *s = isa; s && *s; s++)
        if (*s == '_' && strncmp(s + 1, ext, n) == 0 && (!s[1 + n] || s[1 + n] == '_'))
            return 1;
    return 0;
}

void isa_init(void)
{
    int bus = fdt_path("/cpus"), l;
    for (int n = fdt_next(0); bus >= 0 && n >= 0 && !isa; n = fdt_next(n)) {
        const void *reg = fdt_prop(n, "reg", &l);
        if (fdt_parent(n) == bus && reg && fdt_cells(reg, l >= 8 ? 2 : 1) == cpus[0].hart)
            isa = fdt_prop(isa_node = n, "riscv,isa", &l);
    }
    has_pbmt = isa_has("svpbmt");
    has_sstc = isa_has("sstc");
    has_svvptc = isa_has("svvptc");
    if (isa_letter('v')) {
        csr_set(sstatus, SR_VS);
        if (csr_read(sstatus) & SR_VS)
            vlenb = vector_length();
        csr_clear(sstatus, SR_VS);
        if (vlenb > VLENB_MAX)
            vlenb = 0;
        kprintf("rainyday: vectors: %u bits%s\n", vlenb * 8, vlenb ? "" : " (not offered: too long, or not there)");
    }
    if (isa_has("zicboz"))
        cboz = fdt_u32(isa_node, "riscv,cboz-block-size", 0);
}

/* senvcfg: cbo.zero for programs, and cbo.clean, .flush and .inval (as a
   flush), where the CPU has them */
void envcfg_init(void)
{
    uint64_t v = (cboz ? 1UL << 7 : 0) | (isa_has("zicbom") ? 1UL << 6 | 1UL << 4 : 0);
    if (v)
        csr_write(0x10A, v);
}

/* riscv_hwprobe(pairs, count, cpusetsize, cpus, flags): what the CPUs have,
   Linux's keys (uapi asm/hwprobe.h); one not known: key -1. All CPUs are
   taken as alike, so which are asked about does not matter. */
long sys_hwprobe(struct trapframe *tf)
{
    static const struct { const char *name; uint64_t bit; } exts[] = {
        { "zba", 1ULL << 3 }, { "zbb", 1ULL << 4 }, { "zbs", 1ULL << 5 }, { "zbc", 1ULL << 7 },
        { "zfh", 1ULL << 27 }, { "zfhmin", 1ULL << 28 }, { "zihintntl", 1ULL << 29 }, { "zfa", 1ULL << 32 },
        { "zacas", 1ULL << 34 }, { "zicond", 1ULL << 35 }, { "zihintpause", 1ULL << 36 },
    };
    uint64_t at = tf_arg(tf, 0), n = tf_arg(tf, 1);
    if (tf_arg(tf, 4))                  /* (RISCV_HWPROBE_WHICH_CPUS: not here) */
        return -EINVAL;
    for (; n; n--, at += 16) {
        struct { int64_t key; uint64_t value; } p;
        if (copy_from_user(&p, at, sizeof p))
            return -EFAULT;
        p.value = 0;
        switch (p.key) {
        case 3:                         /* BASE_BEHAVIOR */
            p.value = 1;                /* IMA */
            break;
        case 4:                         /* IMA_EXT_0 */
            p.value = (isa_letter('f') && isa_letter('d') ? 1 : 0) | (isa_letter('c') ? 2 : 0) | (vlenb ? 4 : 0) |
                      (cboz ? 1ULL << 6 : 0);
            for (unsigned i = 0; i < sizeof exts / sizeof exts[0]; i++)
                if (isa_has(exts[i].name))
                    p.value |= exts[i].bit;
            break;
        case 5:                         /* CPUPERF_0: misaligned accesses: not known */
            break;
        case 6:                         /* ZICBOZ_BLOCK_SIZE */
            p.value = cboz;
            break;
        case 7:                         /* HIGHEST_VIRT_ADDRESS */
            p.value = USER_TOP - 1;
            break;
        case 8:                         /* TIME_CSR_FREQ */
            p.value = fdt_u32(fdt_path("/cpus"), "timebase-frequency", 0);
            break;
        default:
            p.key = -1;
        }
        if (copy_to_user(at, &p, sizeof p))
            return -EFAULT;
    }
    return 0;
}

/* a bit per letter, as Linux; only what a program may use: no H */
uint64_t arch_hwcap(void)
{
    uint64_t h = 0;
    for (const char *c = "imafdc"; *c; c++)
        if (isa_letter(*c))
            h |= 1UL << (*c - 'a');
    if (vlenb)
        h |= 1UL << ('v' - 'a');
    return h;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    for (int c = 0; c < MAXCPU; c++) {  /* (the CPUs taken as alike) */
        if (!cpus[c].online)
            continue;
        APPEND("processor\t: %d\nhart\t\t: %llu\nisa\t\t: rv" XLEN_NAME, c, (unsigned long long)cpus[c].hart);
        for (const char *l = "imafdc"; *l; l++)
            if (isa_letter(*l))
                APPEND("%c", *l);
        if (vlenb)
            APPEND("v");
        APPEND("\nmmu\t\t: " MMU_NAME "\n\n");
    }
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)       /* (the seed CSR, Zkr, is the firmware's to grant: not used) */
{
    (void)v;
    return 0;
}
