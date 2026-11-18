/* Rainyday: /dev/fb0, Linux's framebuffer device (fbdev), over the linear
   framebuffer the boot loader set up (direct RGB only; an EGA text screen
   has none). One mode: the loader's. Programs read and write it, or map
   it (mmap) and draw; KDSETMODE on the console keeps the text console off
   it meanwhile. */
#include <stdint.h>
#include "fb.h"
#include "../multiboot.h"
#include "../mm.h"
#include "../proc.h"
#include "../errno.h"
#include "../lib/string.h"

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

int fb_present(void)
{
    return boot.fb_addr && boot.fb_type == 1 &&
           (boot.fb_bpp == 32 || boot.fb_bpp == 24 || boot.fb_bpp == 16);
}

uint64_t fb_size(void)
{
    return (uint64_t)boot.fb_pitch * boot.fb_height;
}

static uint8_t *map(void)
{
    if (!mem)
        mem = ioremap(boot.fb_addr, fb_size());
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
    if (write)
        memcpy(m + *off, buf, n);
    else
        memcpy(buf, m + *off, n);
    *off += n;
    return (long)n;
}

static void var_info(struct fb_var_screeninfo *v)
{
    memset(v, 0, sizeof *v);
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
    struct proc *p = current;
    switch (req) {
    case FBIOGET_VSCREENINFO:
        if (!uvm_range_ok(p, arg, sizeof(struct fb_var_screeninfo)))
            return -EFAULT;
        var_info((struct fb_var_screeninfo *)arg);
        return 0;
    case FBIOPUT_VSCREENINFO: {         /* only the mode it is in */
        if (!uvm_range_ok(p, arg, sizeof(struct fb_var_screeninfo)))
            return -EFAULT;
        struct fb_var_screeninfo *u = (struct fb_var_screeninfo *)arg;
        if ((u->xres && u->xres != boot.fb_width) || (u->yres && u->yres != boot.fb_height) ||
            (u->bits_per_pixel && u->bits_per_pixel != boot.fb_bpp))
            return -EINVAL;
        var_info(u);                    /* what it is, as Linux answers */
        return 0;
    }
    case FBIOGET_FSCREENINFO: {
        if (!uvm_range_ok(p, arg, sizeof(struct fb_fix_screeninfo)))
            return -EFAULT;
        struct fb_fix_screeninfo *x = (struct fb_fix_screeninfo *)arg;
        memset(x, 0, sizeof *x);
        memcpy(x->id, "rainydayfb", 11);
        x->smem_start = (unsigned long)boot.fb_addr;
        x->smem_len = (uint32_t)fb_size();
        x->type = FB_TYPE_PACKED_PIXELS;
        x->visual = FB_VISUAL_TRUECOLOR;
        x->line_length = boot.fb_pitch;
        return 0;
    }
    case FBIOPAN_DISPLAY:               /* one screen, never panned */
        return 0;
    case FBIOBLANK:
        return 0;
    case FBIOGETCMAP:                   /* true colour: the map is kept, as Linux's */
    case FBIOPUTCMAP: {                 /* pseudo-palette, and changes nothing drawn */
        struct { uint32_t start, len; uint64_t r, g, b, t; } c;    /* struct fb_cmap */
        if (!uvm_range_ok(current, arg, sizeof c))
            return -EFAULT;
        memcpy(&c, (void *)arg, sizeof c);
        if (c.start >= 256 || c.len > 256 - c.start)
            return -EINVAL;
        uint64_t col[4] = { c.r, c.g, c.b, c.t };
        for (int k = 0; k < 4; k++) {
            if (!col[k])                /* (transp may be left out) */
                continue;
            if (!uvm_range_ok(current, col[k], (uint64_t)c.len * 2))
                return -EFAULT;
            if (req == FBIOPUTCMAP)
                memcpy(&cmap[k][c.start], (void *)col[k], (size_t)c.len * 2);
            else
                memcpy((void *)col[k], &cmap[k][c.start], (size_t)c.len * 2);
        }
        return 0;
    }
    }
    return -ENOTTY;
}

long fb_mmap(uint64_t len, int prot, uint64_t off)
{
    if (off & (PAGE_SIZE - 1) || off >= fb_size() || len > PAGE_ROUND_UP(fb_size()) - off)
        return -EINVAL;
    return uvm_map_device(current, len, prot, boot.fb_addr + off);
}
