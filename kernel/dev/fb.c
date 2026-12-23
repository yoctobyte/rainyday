/* Rainyday: /dev/fb0, Linux's framebuffer device (fbdev), over the linear
   framebuffer the boot loader set up (direct RGB only; an EGA text screen
   has none). One mode: the loader's. Programs read and write it, or map
   it (mmap) and draw; KDSETMODE on the console keeps the text console off
   it meanwhile.

   Once a display driver (a process: dev/dri.c) holds the card, /dev/fb0
   is its console buffer instead, as Linux's fbdev emulation is the DRM
   driver's: what the card shows while no DRM client sets a mode, 32 bits
   a pixel, x8r8g8b8, in the card's memory (mapped write-combining) or in
   the driver's memory (a memfd's pages; while /dev/fb0 is mapped or
   written, the driver is told it changed, and shows it). */
#include <stdint.h>
#include "fb.h"
#include "../multiboot.h"
#include "../mm.h"
#include "../proc.h"
#include "../errno.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../fs.h"

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPUT_VSCREENINFO 0x4601
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOGETCMAP         0x4604
#define FBIOPUTCMAP         0x4605
#define FBIOPAN_DISPLAY     0x4606
#define FBIOBLANK           0x4611

#define FB_TYPE_PACKED_PIXELS 0
#define FB_VISUAL_TRUECOLOR   2

struct fb_bitfield {
    uint32_t offset, length, msb_right;
};

struct fb_var_screeninfo {
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
    uint32_t bits_per_pixel, grayscale;
    struct fb_bitfield red, green, blue, transp;
    uint32_t nonstd, activate, height, width, accel_flags;
    uint32_t pixclock, left_margin, right_margin, upper_margin, lower_margin;
    uint32_t hsync_len, vsync_len, sync, vmode, rotate, colorspace;
    uint32_t reserved[4];
};

struct fb_fix_screeninfo {
    char id[16];
    unsigned long smem_start;
    uint32_t smem_len, type, type_aux, visual;
    uint16_t xpanstep, ypanstep, ywrapstep;
    uint32_t line_length;
    unsigned long mmio_start;
    uint32_t mmio_len, accel;
    uint16_t capabilities;
    uint16_t reserved[2];
};

static uint8_t *mem;                    /* mapped on first use */
static uint16_t cmap[4][256];           /* FBIOPUTCMAP's colour map: red, green, blue, transp */

static int gone;                        /* its device went to the gate */

/* the display driver's console buffer, while one is attached */
static struct {
    int on;
    uint64_t pa;                        /* in the card's memory: its address; or 0 */
    struct file *mf;                    /* in memory: the server's memfd (held), at moff */
    struct file *dev;                   /* in the card's memory: the server's gated device (held: a
                                           mapping of fb0 holds it too, 0053) */
    uint64_t moff;
    uint8_t *va;                        /* mapped in the kernel */
    uint32_t width, height, pitch;
    int dirty, mapped;                  /* (in memory) written, mapped: to be shown */
} drv;

static struct { uint64_t pa, len; uint8_t *va; } vram_maps[4];   /* (ioremap's: kept) */

void fb_driver_attach(uint64_t pa, struct file *mf, uint64_t moff, void *va, uint32_t w, uint32_t h,
                      uint32_t pitch)
{
    fb_driver_detach();
    if (pa) {
        int i;
        for (i = 0; i < 4 && vram_maps[i].pa && vram_maps[i].pa != pa; i++)
            ;
        if (i == 4)
            i = 0;                      /* (a fifth card's buffer: the first slot's mapping redone) */
        uint64_t need = (uint64_t)pitch * h;
        if (vram_maps[i].pa != pa || vram_maps[i].len < need) {
            /* (kept by address and length: a mapping made smaller, used
               for a larger buffer at the same address, had fb_rw write
               past it, into whatever ioremap gave next: the second
               audit's gate H3) */
            vram_maps[i].va = ioremap_wc(pa, need);
            vram_maps[i].pa = vram_maps[i].va ? pa : 0;
            vram_maps[i].len = vram_maps[i].va ? need : 0;
        }
        va = vram_maps[i].va;
        if (!va)
            return;
    }
    if (mf)
        mf->refs++;
    drv.pa = pa;
    drv.mf = pa ? 0 : mf;
    drv.dev = pa ? mf : 0;
    drv.moff = moff;
    drv.va = va;
    drv.width = w, drv.height = h, drv.pitch = pitch;
    drv.dirty = drv.mapped = 0;
    drv.on = 1;
}

void fb_driver_detach(void)
{
    if (!drv.on)
        return;
    drv.on = 0;
    if (drv.mf)
        file_put(drv.mf);
    if (drv.dev)
        file_put(drv.dev);
    drv.mf = drv.dev = 0;
}

int fb_driver_drawn(void)
{
    int d = drv.on && !drv.pa && (drv.dirty || drv.mapped);
    drv.dirty = 0;
    return d;
}

void fb_gated(uint64_t pa, uint64_t len)
{
    if (boot.fb_addr >= pa && boot.fb_addr < pa + len)
        gone = 1;
}

void fb_ungated(uint64_t pa, uint64_t len)
{
    if (boot.fb_addr >= pa && boot.fb_addr < pa + len)
        gone = 0;
}

int fb_present(void)
{
    if (drv.on)
        return 1;
    return !gone && boot.fb_addr && boot.fb_type == 1 &&
           (boot.fb_bpp == 32 || boot.fb_bpp == 24 || boot.fb_bpp == 16);
}

uint64_t fb_size(void)
{
    if (drv.on)
        return (uint64_t)drv.pitch * drv.height;
    return (uint64_t)boot.fb_pitch * boot.fb_height;
}

static uint8_t *map(void)
{
    if (drv.on)
        return drv.va;
    if (!mem)
        mem = ioremap_wc(boot.fb_addr, fb_size());
    return mem;
}

long fb_rw(uint64_t *off, void *buf, uint64_t n, int write)
{
    uint8_t *m = map();
    if (!m)
        return -ENOMEM;
    if (*off >= fb_size())
        return write ? -ENOSPC : 0;
    if (n > fb_size() - *off)
        n = fb_size() - *off;
    if (write) {
        memcpy(m + *off, buf, n);
        drv.dirty = 1;
    } else
        memcpy(buf, m + *off, n);
    *off += n;
    return (long)n;
}

static void var_info(struct fb_var_screeninfo *v)
{
    memset(v, 0, sizeof *v);
    if (drv.on) {
        v->xres = v->xres_virtual = drv.width;
        v->yres = v->yres_virtual = drv.height;
        v->bits_per_pixel = 32;
        v->red = (struct fb_bitfield){ 16, 8, 0 };
        v->green = (struct fb_bitfield){ 8, 8, 0 };
        v->blue = (struct fb_bitfield){ 0, 8, 0 };
        v->height = v->width = 0xFFFFFFFFu;
        return;
    }
    v->xres = v->xres_virtual = boot.fb_width;
    v->yres = v->yres_virtual = boot.fb_height;
    v->bits_per_pixel = boot.fb_bpp;
    v->red = (struct fb_bitfield){ boot.fb_rpos, boot.fb_rsize, 0 };
    v->green = (struct fb_bitfield){ boot.fb_gpos, boot.fb_gsize, 0 };
    v->blue = (struct fb_bitfield){ boot.fb_bpos, boot.fb_bsize, 0 };
    v->height = v->width = 0xFFFFFFFFu;  /* its size in mm: not known */
    v->pixclock = 0;
}

long fb_ioctl(uint64_t req, unsigned long arg)
{
    switch (req) {
    case FBIOGET_VSCREENINFO: {
        struct fb_var_screeninfo v;
        var_info(&v);
        return copy_to_user(arg, &v, sizeof v);
    }
    case FBIOPUT_VSCREENINFO: {         /* only the mode it is in */
        struct fb_var_screeninfo v, *u = &v;
        if (copy_from_user(u, arg, sizeof *u))
            return -EFAULT;
        struct fb_var_screeninfo now;
        var_info(&now);
        if ((u->xres && u->xres != now.xres) || (u->yres && u->yres != now.yres) ||
            (u->bits_per_pixel && u->bits_per_pixel != now.bits_per_pixel))
            return -EINVAL;
        var_info(u);                    /* what it is, as Linux answers */
        return copy_to_user(arg, u, sizeof *u);
    }
    case FBIOGET_FSCREENINFO: {
        struct fb_fix_screeninfo xi, *x = &xi;
        memset(x, 0, sizeof *x);
        memcpy(x->id, "rainydayfb", 11);
        x->smem_start = drv.on ? (unsigned long)drv.pa : (unsigned long)boot.fb_addr;
        x->smem_len = (uint32_t)fb_size();
        x->type = FB_TYPE_PACKED_PIXELS;
        x->visual = FB_VISUAL_TRUECOLOR;
        x->line_length = drv.on ? drv.pitch : boot.fb_pitch;
        return copy_to_user(arg, x, sizeof *x);
    }
    case FBIOPAN_DISPLAY:               /* one screen, never panned */
        return 0;
    case FBIOBLANK:
        return 0;
    case FBIOGETCMAP:                   /* true colour: the map is kept, as Linux's */
    case FBIOPUTCMAP: {                 /* pseudo-palette, and changes nothing drawn */
        struct { uint32_t start, len; uint64_t r, g, b, t; } c;    /* struct fb_cmap */
        if (copy_from_user(&c, arg, sizeof c))
            return -EFAULT;
        if (c.start >= 256 || c.len > 256 - c.start)
            return -EINVAL;
        uint64_t col[4] = { c.r, c.g, c.b, c.t };
        for (int k = 0; k < 4; k++) {
            if (!col[k])                /* (transp may be left out) */
                continue;
            long r;
            if (req == FBIOPUTCMAP) {
                uint16_t in[256];       /* (whole, or not at all) */
                if (!(r = copy_from_user(in, col[k], (uint64_t)c.len * 2)))
                    memcpy(&cmap[k][c.start], in, (size_t)c.len * 2);
            } else {
                r = copy_to_user(col[k], &cmap[k][c.start], (uint64_t)c.len * 2);
            }
            if (r)
                return r;
        }
        return 0;
    }
    }
    return -ENOTTY;
}

/* its memory for a mapping, as dev/dri.c's dri_mmap answers: a memfd's
   pages (*mapf, held, at *foff) or a physical range (*pa, write-combining) */
long fb_mmap(uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff, uint64_t *pa,
             struct file **devf)
{
    (void)prot;
    *mapf = 0;
    *devf = 0;
    if (off & (PAGE_SIZE - 1) || off >= fb_size() || len > PAGE_ROUND_UP(fb_size()) - off)
        return -EINVAL;
    if (drv.on && drv.mf) {
        drv.mf->refs++;
        *mapf = drv.mf;
        *foff = drv.moff + off;
        drv.mapped = 1;                 /* (drawn on from now on: shown while it is attached) */
        return 0;
    }
    *pa = (drv.on ? drv.pa : boot.fb_addr) + off;
    if (drv.on && drv.dev) {
        drv.dev->refs++;                /* (the mapping holds the card's driver: 0053) */
        *devf = drv.dev;
    }
    return 0;
}
