/* Rainyday: kernel/arch/armv6/vfp11.c's arithmetic next to the CPU's own
   (vfptest.sh: for ARM, run by qemu-arm, whose floating point is complete
   and exact): random instructions on random and awkward operands, every
   rounding, FZ and DN; registers and FPSCR alike after each. Its own bugs
   apart, that is what an ARM1176 leaves to software. */
#define VFP_TEST
#include "../kernel/arch/armv6/vfp11.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static uint64_t seed = 88172645463325252ULL;
static uint32_t rnd(void) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return (uint32_t)(seed >> 16); }

static uint32_t single(void)
{
    static const uint32_t odd[] = { 0, 1, 0x7FFFFF, 0x800000, 0x800001, 0x3F800000, 0x3F800001, 0x3F7FFFFF, 0x7F7FFFFF, 0x7F800000,
                                    0x7F800001, 0x7FBFFFFF, 0x7FC00000, 0x7FC12345, 0x4EFFFFFF, 0x4F000000, 0x4F7FFFFF, 0x4F800000, 0x3F000000, 0x3FC00000 };
    uint32_t k = rnd() % 8, r = rnd();
    if (k < 2) return odd[r % (sizeof odd / 4)] | (r & 1u << 31);
    if (k == 2) return r & 0x807FFFFF;                          /* subnormal */
    if (k == 3) return (r & 0x807FFFFF) | (1 + rnd() % 30) << 23;       /* tiny */
    if (k < 6) return (r & 0x807FFFFF) | (110 + rnd() % 52) << 23;      /* about 1, and integers */
    return r;
}
static uint64_t dbl(void)
{
    static const uint64_t odd[] = { 0, 1, 0xFFFFFFFFFFFFFULL, 0x10000000000000ULL, 0x3FF0000000000000ULL, 0x3FF0000000000001ULL, 0x3FEFFFFFFFFFFFFFULL,
        0x7FEFFFFFFFFFFFFFULL, 0x7FF0000000000000ULL, 0x7FF0000000000001ULL, 0x7FF7FFFFFFFFFFFFULL, 0x7FF8000000000000ULL, 0x7FF8123456789ABCULL,
        0x41DFFFFFFFC00000ULL, 0x41E0000000000000ULL, 0x41EFFFFFFFE00000ULL, 0x41EFFFFFFFF00000ULL, 0x41DFFFFFFFE00000ULL, 0x3FE0000000000000ULL,
        0x36A0000000000000ULL, 0x380FFFFFF0000000ULL, 0x47EFFFFFF0000000ULL };
    uint32_t k = rnd() % 8;
    uint64_t r = (uint64_t)rnd() << 32 | rnd(), f = r & 0x800FFFFFFFFFFFFFULL;
    if (rnd() % 3 == 0) f &= ~0xFFFFFFFFFULL << (rnd() % 2 ? 0 : 8);      /* (few bits: exact halves) */
    if (k < 2) return odd[r % (sizeof odd / 8)] | (r & 1ULL << 63);
    if (k == 2) return f;
    if (k == 3) return f | (uint64_t)(1 + rnd() % 60) << 52;
    if (k == 4) return f | (uint64_t)(1023 - 160 + rnd() % 300) << 52;    /* about a single's range */
    if (k < 7) return f | (uint64_t)(1010 + rnd() % 50) << 52;
    return r;
}

static uint32_t *code;
static void really(struct fpstate *f)
{
    __asm__ volatile ("vldmia %0, {d0-d15}\n\tvmsr fpscr, %1\n\tblx %2\n\tvstmia %0, {d0-d15}\n\tvmrs %1, fpscr"
                      : : "r"(f->d), "r"(f->fpscr), "r"(code) : "lr", "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10",
                      "d11", "d12", "d13", "d14", "d15");
}

int main(int argc, char **argv)
{
    /* p, q, r, s; the further ones' number and N */
    static const uint8_t ext[] = { 0x00, 0x01, 0x02, 0x03, 0x08, 0x09, 0x0A, 0x0B, 0x0F, 0x10, 0x11, 0x18, 0x19, 0x1A, 0x1B };
    long n = argc > 1 ? atol(argv[1]) : 1000000, bad = 0, count[32] = { 0 };
    seed ^= argc > 2 ? strtoull(argv[2], 0, 0) * 0x9E3779B97F4A7C15ULL : 0;
    code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (long i = 0; i < n && bad < 10; i++) {
        uint32_t k = rnd() % 24, is_dbl = rnd() & 1, w = 0xEE000A00 | is_dbl << 8;
        uint32_t d = rnd() & 7, a = rnd() & 7, m = rnd() & 7, x = rnd();
        w |= d << 12 | m;
        if (k < 9)
            w |= (k >> 3) << 23 | (k >> 1 & 3) << 20 | (k & 1) << 6 | a << 16;
        else
            w |= 0xB00040 | (uint32_t)(ext[k - 9] >> 1) << 16 | (ext[k - 9] & 1u) << 7;
        /* a single's lowest bit, where there is one */
        int e = k < 9 ? -1 : ext[k - 9];
        if (e == 0x0F ? is_dbl : e >= 0x18 || !is_dbl) w |= (x & 1) << 22;
        if (e == 0x0F ? !is_dbl : e == 0x10 || e == 0x11 || !is_dbl) w |= (x >> 1 & 1) << 5;
        if (e < 0 && !is_dbl) w |= (x >> 2 & 1) << 7;
        if (e == 0x0A || e == 0x0B) w &= ~0x2Fu;
        struct fpstate f, g, was;
        memset(&f, 0, sizeof f);
        int from_dbl = e == 0x10 || e == 0x11 ? 0 : is_dbl;
        for (int r = 0; r < 8; r++)
            f.d[r] = from_dbl ? dbl() : e == 0x10 || e == 0x11 ? (uint64_t)rnd() << 32 | (rnd() >> rnd() % 32) : (uint64_t)single() << 32 | single();
        if (e < 0 && rnd() % 4 == 0)    /* sums that nearly go away */
            f.d[d] = f.d[a] ^ (rnd() & 1 ? 1ULL << 63 : 0) ^ (rnd() & 7);
        f.fpscr = (rnd() & 3) << 22 | (rnd() % 4 == 0 ? FZ : 0) | (rnd() % 4 == 0 ? DN : 0);
        g = was = f;
        code[0] = w;
        code[1] = 0xE12FFF1E;           /* bx lr */
        __builtin___clear_cache((char *)code, (char *)(code + 2));
        really(&f);
        __asm__ volatile ("vmrs %0, fpscr" : "=r"(f.fpscr));
        int r = vfp_do(&g, w);
        count[k]++;
        if (r < 0 || memcmp(f.d, g.d, 64) || f.fpscr != g.fpscr) {
            bad++;
            printf("vfptest: %08x fpscr %08x: %s; the CPU's %08x, ours %08x\n", w, was.fpscr, r < 0 ? "not done" : "differs", f.fpscr, g.fpscr);
            for (int q = 0; q < 8; q++)
                if (f.d[q] != g.d[q] || q == (int)d || q == (int)a || q == (int)m)
                    printf("  d%d was %016llx, the CPU's %016llx, ours %016llx\n", q, (unsigned long long)was.d[q],
                           (unsigned long long)f.d[q], (unsigned long long)g.d[q]);
        }
    }
    printf("vfptest: %s\n", bad ? "FAIL" : "ok");
    return bad != 0;
}
