/* Rainyday: the screen a loader leaves on the machines with a device tree
   (boot.fb_*, for dev/screen.c and dev/fb.c):
   - UEFI's, which our stub asked for (efi_stub.c, rainyday,framebuffer);
   - a "simple-framebuffer" node (U-Boot, a Raspberry Pi's firmware, m1n1);
   - QEMU's ramfb (-device ramfb): a piece of RAM the machine shows, told
     to it through its fw_cfg device. No firmware is needed for this one.
   - a Raspberry Pi's firmware, asked through its mailbox (armv6).
   Its memory, where it is RAM, is kept from the allocator. */
#include <stdint.h>
#include "asm/io.h"
#include "asm/barrier.h"
#include "../../mm.h"
#include "../../multiboot.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../dev/screen.h"
#include "common.h"

void screen_text_cursor(uint16_t pos) { (void)pos; }

static void rgb(int r, int rs, int g, int gs, int b, int bs)
{
    boot.fb_type = 1;
    boot.fb_rpos = (uint8_t)r, boot.fb_rsize = (uint8_t)rs;
    boot.fb_gpos = (uint8_t)g, boot.fb_gsize = (uint8_t)gs;
    boot.fb_bpos = (uint8_t)b, boot.fb_bsize = (uint8_t)bs;
}

static void found(uint64_t pa, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp)
{
    boot.fb_addr = pa;
    boot.fb_width = w, boot.fb_height = h, boot.fb_pitch = pitch;
    boot.fb_bpp = (uint8_t)bpp;
}

/* efi_stub.c's: the address, then width, height, pitch, and red's, green's
   and blue's place and size, a byte each (blue's in the last word) */
static int from_efi(void)
{
    int l;
    const uint8_t *p = fdt_prop(fdt_path("/chosen"), "rainyday,framebuffer", &l);
    if (!p || l != 28)
        return 0;
    found(fdt_cells(p, 2), (uint32_t)fdt_cells(p + 8, 1), (uint32_t)fdt_cells(p + 12, 1), (uint32_t)fdt_cells(p + 16, 1), 32);
    rgb(p[20], p[21], p[22], p[23], p[24], p[25]);
    return 1;
}

static int from_tree(void)
{
    static const struct { const char *name; uint8_t bpp, r, rs, g, gs, b, bs; } formats[] = {
        { "a8r8g8b8", 32, 16, 8, 8, 8, 0, 8 }, { "x8r8g8b8", 32, 16, 8, 8, 8, 0, 8 },
        { "a8b8g8r8", 32, 0, 8, 8, 8, 16, 8 }, { "x8b8g8r8", 32, 0, 8, 8, 8, 16, 8 },
        { "r8g8b8", 24, 16, 8, 8, 8, 0, 8 }, { "r5g6b5", 16, 11, 5, 5, 6, 0, 5 },
    };
    for (int n = fdt_find(0, "simple-framebuffer"); n >= 0; n = fdt_find(n, "simple-framebuffer")) {
        uint64_t a, s;
        int l;
        const char *f = fdt_prop(n, "format", &l);
        uint32_t w = fdt_u32(n, "width", 0), h = fdt_u32(n, "height", 0), p = fdt_u32(n, "stride", 0);
        if (!f || !w || !h || fdt_reg(n, 0, &a, &s) < 0)
            continue;
        for (unsigned i = 0; i < sizeof formats / sizeof formats[0]; i++)
            if (strcmp(f, formats[i].name) == 0 && p >= w * formats[i].bpp / 8 && (uint64_t)p * h <= s) {
                found(a, w, h, p, formats[i].bpp);
                rgb(formats[i].r, formats[i].rs, formats[i].g, formats[i].gs, formats[i].b, formats[i].bs);
                return 1;
            }
    }
    return 0;
}

/* ---- ramfb (QEMU's docs/specs/fw_cfg.rst; hw/display/ramfb.c) ---- */

#define RAMFB_W 1024
#define RAMFB_H 768
#define FW_DIR  0x19                    /* the list of files */

static uint16_t ramfb_file(volatile uint8_t *r)        /* its selector; 0: there is none */
{
    writew(__builtin_bswap16(FW_DIR), r + 8);
    uint32_t n = 0;
    for (int i = 0; i < 4; i++)
        n = n << 8 | readb(r);
    for (uint32_t k = 0; k < n && k < 256; k++) {
        uint8_t e[64];                  /* size, selector, reserved, name */
        for (int i = 0; i < 64; i++)
            e[i] = readb(r);
        e[63] = 0;
        if (strcmp((const char *)e + 8, "etc/ramfb") == 0)
            return (uint16_t)(e[4] << 8 | e[5]);
    }
    return 0;
}

static uint64_t room(uint64_t len)      /* a piece of RAM not the initramfs's; 0: none */
{
    for (int i = boot.nmmap - 1; i >= 0; i--) {
        uint64_t lo = boot.mmap[i].addr, at = lo + boot.mmap[i].len;
        while (at >= lo + len) {
            at = (at - len) & ~0xFFFFULL;
            if (at < lo)
                break;
            int m = 0;
            while (m < boot.nmods && (at >= boot.mods[m].end || at + len <= boot.mods[m].start))
                m++;
            if (m == boot.nmods)
                return at;
            at = boot.mods[m].start;
        }
    }
    return 0;
}

static int from_ramfb(void)
{
    static struct { uint32_t control, length; uint64_t address; } dma __attribute__((aligned(16)));
    static uint32_t cfg[7];             /* address (2), format, flags, width, height, pitch */
    uint64_t a, s;
    int n = fdt_find(0, "qemu,fw-cfg-mmio");
    volatile uint8_t *r = n >= 0 && fdt_reg(n, 0, &a, &s) == 0 && s >= 24 ? ioremap(a, s) : 0;
    uint16_t sel = r ? ramfb_file(r) : 0;
    uint64_t at = sel ? room((uint64_t)RAMFB_W * RAMFB_H * 4) : 0;
    if (!at)
        return 0;
    cfg[0] = __builtin_bswap32((uint32_t)(at >> 32));
    cfg[1] = __builtin_bswap32((uint32_t)at);
    cfg[2] = __builtin_bswap32(0x34325258);     /* XRGB8888 (its fourcc, XR24) */
    cfg[4] = __builtin_bswap32(RAMFB_W);
    cfg[5] = __builtin_bswap32(RAMFB_H);
    cfg[6] = __builtin_bswap32(RAMFB_W * 4);
    dma.control = __builtin_bswap32((uint32_t)sel << 16 | 0x18);        /* select, write */
    dma.length = __builtin_bswap32(sizeof cfg);
    dma.address = __builtin_bswap64(image_phys(cfg));
    dma_wmb();
    uint64_t p = image_phys(&dma);
    writel(__builtin_bswap32((uint32_t)(p >> 32)), r + 16);
    writel(__builtin_bswap32((uint32_t)p), r + 20);
    dma_rmb();
    if (*(volatile uint32_t *)&dma.control)     /* (done by now; bit 0: refused) */
        return 0;
    found(at, RAMFB_W, RAMFB_H, RAMFB_W * 4, 32);
    rgb(16, 8, 8, 8, 0, 8);
    return 1;
}

#ifdef ARCH_BOOT_FB
static int from_firmware(void)
{
    uint32_t w, h, pitch;
    uint64_t a = arch_boot_fb(&w, &h, &pitch);
    if (!a)
        return 0;
    found(a, w, h, pitch, 32);
    rgb(16, 8, 8, 8, 0, 8);
    return 1;
}
#else
static int from_firmware(void) { return 0; }
#endif

/* the first there is; its bytes, for the caller to keep from the allocator */
uint64_t boot_fb_find(void)
{
    return from_efi() || from_tree() || from_ramfb() || from_firmware() ? (uint64_t)boot.fb_pitch * boot.fb_height : 0;
}
