/* Rainyday: what the loader hands over: the device tree (boot_dtb, a
   register at entry): RAM, the command line and the initramfs (/chosen). */
#include <stdint.h>
#include "asm/layout.h"
#include "../../mm.h"
#include "../../multiboot.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../dev/virtio.h"
#include "../../dev/screen.h"
#include "../../kprintf.h"
#include "common.h"

extern char _start[], _end[];

struct bootinfo boot;
struct boot_beside boot_beside;

int dtb_init(void)
{
    static int r = 1;
    if (r > 0)                          /* (boot.S mapped it, in the direct map's first part) */
        r = boot_dtb && !(boot_dtb & 7) && boot_dtb - RAM_BASE < DIRECT_MAP_SIZE ? fdt_init(P2V(boot_dtb)) : -1;
    return r;
}

int fdt_irq(int node, int i, int *level)
{
    uint32_t c[3];
    int n = fdt_interrupt(node, i, c, 3);
    return n < 1 ? -1 : irq_spec(c, n, level);
}

void virtio_mmio_scan(void)
{
    for (int n = fdt_find(0, "virtio,mmio"); n >= 0; n = fdt_find(n, "virtio,mmio")) {
        uint64_t a, s;
        int level, irq = fdt_irq(n, 0, &level);
        if (irq > 0 && fdt_reg(n, 0, &a, &s) == 0)
            virtio_mmio_add(a, s, (uint32_t)irq);
    }
}

static void add_ram(uint64_t lo, uint64_t hi)
{
    if (lo >= hi || boot.nmmap == BOOT_MMAP)
        return;
    boot.mmap[boot.nmmap++] = (struct boot_region){ lo, hi - lo, 1 };
}

/* [lo, hi) is not the allocator's (whole pages) */
static void take_out(uint64_t lo, uint64_t hi)
{
    lo = PAGE_ROUND_DOWN(lo);
    hi = PAGE_ROUND_UP(hi);
    for (int i = 0, n = boot.nmmap; i < n; i++) {
        struct boot_region *r = &boot.mmap[i];
        uint64_t end = r->addr + r->len;
        if (hi <= r->addr || lo >= end)
            continue;
        uint64_t start = r->addr;
        if (lo > start) {
            r->len = lo - start;
            add_ram(hi, end);
        } else {
            r->addr = hi < end ? hi : end;
            r->len = end - r->addr;
        }
    }
}

/* /reserved-memory's pieces; no-map: the ones not even to be mapped */
static void reserved(int no_map)
{
    int top = fdt_path("/reserved-memory");
    if (top < 0)
        return;
    for (int n = fdt_next(top); n >= 0; n = fdt_next(n)) {
        uint64_t a, l;
        if (fdt_parent(n) != top)
            continue;
        if (!fdt_prop(n, "no-map", 0) == !no_map)
            for (int i = 0; fdt_reg(n, i, &a, &l) == 0; i++)
                take_out(a, a + l);
    }
}

int boot_read(uint32_t magic, uint64_t info)
{
    (void)magic; (void)info;
    memset(&boot, 0, sizeof boot);
    if (dtb_init() < 0)
        return -1;
    for (int n = fdt_next(0); n >= 0; n = fdt_next(n)) {
        int l;
        uint64_t a, s;
        const char *type = fdt_prop(n, "device_type", &l);
        if (type && strcmp(type, "memory") == 0)
            for (int i = 0; fdt_reg(n, i, &a, &s) == 0; i++)
                add_ram(a, a + s);
    }
    if (!boot.nmmap)
        return -1;
    reserved(1);
    vm_map_ram();                       /* (all of it, what is kept below too) */
    reserved(0);
    uint64_t a, s;
    for (int i = 0; fdt_reserved(i, &a, &s) == 0; i++)
        take_out(a, a + s);
    take_out(boot_dtb, boot_dtb + fdt_size());

    take_out(boot_beside.keep_lo, boot_beside.keep_hi);
#ifdef ARCH_IMAGE_TAKEN_OUT
    take_out(image_phys(_start), image_phys(_end));
    take_out(0, PAGE_SIZE);             /* (0: no frame, to the allocator's callers) */
#endif

    int chosen = fdt_path("/chosen"), l, l2;
    const char *args = fdt_prop(chosen, "bootargs", &l);
    for (int i = 0; args && i < l && args[i] && i < (int)sizeof boot.cmdline - 1; i++)
        boot.cmdline[i] = args[i];
    const void *lo = fdt_prop(chosen, "linux,initrd-start", &l), *hi = fdt_prop(chosen, "linux,initrd-end", &l2);
    if (lo && hi) {
        boot.mods[0].start = fdt_cells(lo, l / 4);
        boot.mods[0].end = fdt_cells(hi, l2 / 4);
        boot.nmods = boot.mods[0].start < boot.mods[0].end;
    }
    args = boot_beside.cmdline;
    for (int i = 0; args && args[i] && i < (int)sizeof boot.cmdline - 1; i++)
        boot.cmdline[i] = args[i];
    if (boot_beside.initrd_size) {
        boot.mods[0].start = boot_beside.initrd;
        boot.mods[0].end = boot_beside.initrd + boot_beside.initrd_size;
        boot.nmods = 1;
    }
    a = boot_fb_find();
    if (a)
        take_out(boot.fb_addr, boot.fb_addr + a);
    return 0;
}

/* a word of the command line, before that is taken apart (main.c) */
int cmdline_has(const char *w)
{
    size_t n = strlen(w);
    for (const char *s = boot.cmdline; *s; s++)
        if ((s == boot.cmdline || s[-1] == ' ') && strncmp(s, w, n) == 0 && (!s[n] || s[n] == ' '))
            return 1;
    return 0;
}

void boot_screen(void)
{
    console_keys();                     /* (a display driver may bring a screen later) */
    if (!boot.fb_addr)
        return;
    screen_init();
    if (screen_active())
        kprintf("Hello from the Rainyday Kernel.\n");
}

int boot_ram(uint64_t pa, uint64_t len)
{
    for (int i = 0; i < boot.nmmap; i++) {
        const struct boot_region *r = &boot.mmap[i];
        if (r->type == 1 && pa >= r->addr && pa + len <= r->addr + r->len)
            return 1;
    }
    return 0;
}
