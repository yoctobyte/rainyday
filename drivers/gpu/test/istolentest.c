/* drivers/gpu: host/istolen.c's decoding of Intel graphics' stolen memory,
   on a fake configuration space (Linux's i915_gem_stolen.c gives the same
   sizes: gen9's GMS below 0xF0 in 32 MiB, from 0xF0 in 4 MiB starting at 4;
   CHV's three ranges). make build/istolentest && build/istolentest */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct vfiodev;
static uint8_t cfg[256];
uint32_t vfiodev_cfg_read(struct vfiodev *d, int reg, int width)
{
    (void)d;
    uint32_t v = 0;
    memcpy(&v, cfg + reg, (size_t)width);
    return v;
}
const char *hc_getenv(const char *n) { (void)n; return 0; }
uint64_t intel_graphics_stolen_base, intel_graphics_stolen_size;
void istolen_find(struct vfiodev *dev);
uint64_t istolen_size(int gen, uint16_t gmch);
int istolen_gen(uint16_t device);

static int bad;
static void dev(uint16_t ven, uint16_t id, uint16_t class, uint32_t bsm, uint64_t bsm11, uint16_t gmch)
{
    memset(cfg, 0, sizeof cfg);
    memcpy(cfg, &ven, 2);
    memcpy(cfg + 2, &id, 2);
    memcpy(cfg + 0x0A, &class, 2);
    memcpy(cfg + 0x5C, &bsm, 4);
    memcpy(cfg + 0xC0, &bsm11, 8);
    memcpy(cfg + 0x50, &gmch, 2);
    intel_graphics_stolen_base = intel_graphics_stolen_size = 0;
    istolen_find(0);
}
static void want(const char *what, uint64_t base, uint64_t size)
{
    if (intel_graphics_stolen_base != base || intel_graphics_stolen_size != size) {
        printf("istolentest: FAIL %s: %#llx %#llx, want %#llx %#llx\n", what,
               (unsigned long long)intel_graphics_stolen_base, (unsigned long long)intel_graphics_stolen_size,
               (unsigned long long)base, (unsigned long long)size);
        bad = 1;
    }
}

int main(void)
{
    dev(0x8086, 0x5917, 0x0300, 0x7B800001, 0, 0x0263);         /* KBL (UHD 620): GMS 2, BSM's lock bit */
    want("kaby lake", 0x7B800000, 64u << 20);
    dev(0x8086, 0x3E92, 0x0300, 0x8B000001, 0, 0xF200);         /* CFL: GMS 0xF2: 4 MiB steps from 4 */
    want("coffee lake, 4 MiB steps", 0x8B000000, 12u << 20);
    dev(0x8086, 0x8A52, 0x0300, 0, 0x0000000178000001ull, 0x0500); /* ICL: 64-bit BSM at 0xC0 */
    want("ice lake", 0x178000000ull, 160u << 20);
    dev(0x8086, 0x1616, 0x0300, 0x9F000001, 0, 0x0100);         /* BDW: GMS 1 */
    want("broadwell", 0x9F000000, 32u << 20);
    dev(0x8086, 0x0126, 0x0300, 0xAF000001, 0, 0x0028);         /* SNB: GMS 5 (bits 7:3) */
    want("sandy bridge", 0xAF000000, 160u << 20);
    dev(0x8086, 0x2582, 0x0300, 0x7F800000, 0, 0x0070);         /* i915G (gen3): its size is the host bridge's */
    want("gen3 left alone", 0, 0);
    dev(0x1002, 0x665F, 0x0300, 0x7F800000, 0, 0x0100);         /* not Intel */
    want("not Intel", 0, 0);
    dev(0x8086, 0x5917, 0x0300, 0, 0, 0x0263);                  /* no BSM */
    want("no BSM", 0, 0);
    if (istolen_gen(0x22B0) == 0 || istolen_size(istolen_gen(0x22B0), 0x0090) != (12u << 20) ||
        istolen_size(istolen_gen(0x22B0), 0x00C0) != (40u << 20)) {   /* CHV: GMS 0x12 -> 8 + 4, 0x18 -> 36 + 4 */
        printf("istolentest: FAIL cherry view's ranges (%llu, %llu)\n",
               (unsigned long long)istolen_size(istolen_gen(0x22B0), 0x0090) >> 20,
               (unsigned long long)istolen_size(istolen_gen(0x22B0), 0x00B8) >> 20);
        bad = 1;
    }
    if (!bad)
        printf("istolentest: ok\n");
    return bad;
}
