/* Rainyday: started by UEFI firmware, on the machines with a device tree.
   The Image is a PE program too (its boot.S has the headers); efi_entry runs
   as one, where the firmware put it, with the firmware's page tables, and
   ends as any other loader would: a copy of the kernel at a 2 MiB boundary,
   entered at its first byte (the arch's efi_enter), with a device tree that
   says all: the memory by the firmware's map, not by the tree, what the
   firmware keeps of it (reservations), the command line (LoadOptions) and
   the initramfs (the loader's LoadFile2, as GRUB, systemd-boot and QEMU's
   firmware offer it to Linux).
   Nothing of the kernel is up here: no variables that are written, no
   tables with addresses in them (it does not run where it is linked), only
   memcpy, memset and rtc.c's days_from_civil_k of the rest. */
#include <stdint.h>
#include <stddef.h>
#include "asm/layout.h"
#include "../../lib/string.h"
#include "efi_stub.h"

struct loaded_image {
    uint32_t revision, pad;
    void *parent, *system, *device, *path, *reserved;
    uint32_t options_size, pad2;
    const uint16_t *options;
    void *base;
    uint64_t size;
};
struct load_file {
    status (*load)(struct load_file *f, void *path, uint8_t boot_policy, uint64_t *size, void *buf);
};

int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);     /* rtc.c */
#pragma GCC visibility push(hidden)     /* (else clang asks a table of addresses for them on LoongArch) */
extern char _start[], __bss_start[], _end[];
#pragma GCC visibility pop
/* the arch's: caches cleaned, the MMU off, in (hart: EFI_BOOT_HART's) */
void efi_enter(void *kernel, void *tree, uint64_t bytes, uint64_t hart) __attribute__ ((noreturn));

void efi_say(struct system_table *st, const char *s)
{
    uint16_t w[2] = { 0, 0 };
    for (; *s; s++) {
        if (*s == '\n') {
            w[0] = '\r';
            st->out->string(st->out, w);
        }
        w[0] = (uint8_t)*s;
        st->out->string(st->out, w);
    }
}

int efi_same(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    while (n && *x == *y)
        x++, y++, n--;
    return !n;
}

/* ---- the tree, written anew ---- */

struct out { uint32_t *p; };            /* where the next word goes */

static void prop(struct out *o, uint32_t name, const void *data, uint32_t len)
{
    *o->p++ = be(3);
    *o->p++ = be(len);
    *o->p++ = be(name);
    if (len & 3)
        o->p[len / 4] = 0;              /* (the padding) */
    memcpy(o->p, data, len);
    o->p += (len + 3) / 4;
}

static void prop64(struct out *o, uint32_t name, uint64_t v)
{
    v = __builtin_bswap64(v);
    prop(o, name, &v, 8);
}

/* a piece of the firmware's map that is RAM; keep: not ours after it either */
static int is_ram(const struct desc *d, int *keep)
{
    *keep = !(d->type >= 1 && d->type <= 4) && d->type != 7;    /* (the loader's, the boot services', free) */
    return d->type <= 10 && d->type != 8 && (d->attr & ATTR_WB);
}

struct boot_facts {
    const uint8_t *map;
    uint64_t map_size, desc_size;
    const char *args;                   /* 0: the tree's own */
    uint64_t initrd, initrd_size;
    int64_t epoch;                      /* the firmware's clock; 0: none */
    uint64_t smbios;                    /* SMBIOS 3's entry point; 0: none */
    uint32_t fb[7];                     /* its screen, as bootfb.c takes it (big-endian); [2] 0: none */
};

/* old (a flattened tree) into out, which has room; 0, or -1: not one this can read */
static int write_tree(const uint32_t *old, uint32_t *out, const struct boot_facts *b)
{
    if (old[0] != be(0xD00DFEED))
        return -1;
    const uint8_t *base = (const uint8_t *)old;
    const uint32_t *in = (const uint32_t *)(base + be(old[2])), *end = in + be(old[9]) / 4;
    uint32_t nstr = be(old[8]);

    /* the reservations: its own, then the firmware's memory */
    uint64_t *r = (uint64_t *)(out + 10);
    for (const uint64_t *m = (const uint64_t *)(base + be(old[4])); m[0] || m[1]; m += 2) {
        *r++ = m[0];
        *r++ = m[1];
    }
    uint64_t lo = 0, hi = 0;
    for (uint64_t i = 0; i + b->desc_size <= b->map_size; i += b->desc_size) {
        const struct desc *d = (const struct desc *)(b->map + i);
        int keep;
        if (!is_ram(d, &keep) || !keep)
            continue;
        if (d->phys != hi) {
            if (hi > lo) {
                *r++ = __builtin_bswap64(lo);
                *r++ = __builtin_bswap64(hi - lo);
            }
            lo = d->phys;
        }
        hi = d->phys + d->pages * PG;
    }
    if (hi > lo) {
        *r++ = __builtin_bswap64(lo);
        *r++ = __builtin_bswap64(hi - lo);
    }
    *r++ = 0;
    *r++ = 0;

    /* the names added, behind its own */
    static const char added[] = "bootargs\0linux,initrd-start\0linux,initrd-end\0device_type\0reg\0rainyday,epoch\0rainyday,framebuffer\0rainyday,smbios";
    uint32_t n_args = nstr, n_start = nstr + 9, n_end = nstr + 28, n_type = nstr + 45, n_reg = nstr + 57, n_epoch = nstr + 61, n_fb = nstr + 76, n_smbios = nstr + 97;
    const char *names = (const char *)(base + be(old[3]));
    struct out o = { (uint32_t *)r };
    uint32_t *first = o.p, acells = 2, scells = 1;
    int depth = 0, skip = 0, chosen = 0, had_chosen = 0;
    while (in < end) {
        uint32_t t = be(*in);
        if (t == 1) {                   /* a node */
            const char *name = (const char *)(in + 1);
            uint32_t len = 0;
            while (name[len])
                len++;
            uint32_t words = 1 + len / 4 + 1;
            depth++;
            if (depth == 2 && !skip && len >= 6 && efi_same(name, "memory", 6) && (!name[6] || name[6] == '@'))
                skip = depth;           /* (the firmware's map says it) */
            if (!skip) {
                memcpy(o.p, in, words * 4);
                o.p += words;
            }
            in += words;
            chosen = depth == 2 && len == 6 && efi_same(name, "chosen", 6);
            if (chosen) {
                had_chosen = 1;
        ours:
                if (b->args) {
                    uint32_t n = 0;
                    while (b->args[n])
                        n++;
                    prop(&o, n_args, b->args, n + 1);
                }
                if (b->epoch)
                    prop64(&o, n_epoch, (uint64_t)b->epoch);
                if (b->smbios)
                    prop64(&o, n_smbios, b->smbios);
                if (b->fb[2])
                    prop(&o, n_fb, b->fb, sizeof b->fb);
                if (b->initrd_size) {
                    prop64(&o, n_start, b->initrd);
                    prop64(&o, n_end, b->initrd + b->initrd_size);
                }
                if (depth == 1) {       /* (a tree without the node: made at its end, below) */
                    *o.p++ = be(2);
                    goto memory;
                }
            }
        } else if (t == 2) {            /* a node's end */
            if (depth == 1 && !had_chosen) {
                had_chosen = 1;
                *o.p++ = be(1);
                memcpy(o.p, "chosen\0", 8);
                o.p += 2;
                goto ours;
            }
            if (depth == 1) {
        memory:
                *o.p++ = be(1);
                memcpy(o.p, "memory\0", 8);
                o.p += 2;
                prop(&o, n_type, "memory", 7);
                uint32_t *head = o.p;
                o.p += 3;
                lo = hi = 0;
                for (uint64_t k = 0; k <= b->map_size; k += b->desc_size) {
                    const struct desc *d = (const struct desc *)(b->map + k);
                    int keep, more = k + b->desc_size <= b->map_size;
                    if (more && !is_ram(d, &keep))
                        continue;
                    if (more && d->phys == hi && hi) {
                        hi += d->pages * PG;
                        continue;
                    }
                    if (hi > lo) {
                        uint64_t v[2] = { lo, hi - lo };
                        for (int j = 0; j < 2; j++)
                            for (uint32_t c = j ? scells : acells; c--; )
                                *o.p++ = c > 1 ? 0 : be((uint32_t)(v[j] >> 32 * c));
                    }
                    if (!more)
                        break;
                    lo = d->phys;
                    hi = lo + d->pages * PG;
                }
                head[0] = be(3);
                head[1] = be((uint32_t)((o.p - head - 3) * 4));
                head[2] = be(n_reg);
                *o.p++ = be(2);
            }
            if (!skip)
                *o.p++ = *in;
            if (skip == depth)
                skip = 0;
            in++;
            depth--;
            chosen = 0;
        } else if (t == 3) {            /* a property */
            uint32_t len = be(in[1]), words = 3 + (len + 3) / 4;
            const char *name = names + be(in[2]);
            int drop = skip || (chosen && ((b->args && efi_same(name, "bootargs", 9)) ||
                                           (b->initrd_size && efi_same(name, "linux,initrd-", 13))));
            if (depth == 1 && efi_same(name, "#address-cells", 15))
                acells = be(in[3]);
            if (depth == 1 && efi_same(name, "#size-cells", 12))
                scells = be(in[3]);
            if (!drop) {
                memcpy(o.p, in, words * 4);
                o.p += words;
            }
            in += words;
        } else if (t == 9) {
            break;
        } else {
            in++;
        }
    }
    *o.p++ = be(9);

    uint32_t size = (uint32_t)((o.p - first) * 4);
    char *s = (char *)o.p;
    memcpy(s, names, nstr);
    memcpy(s + nstr, added, sizeof added);
    out[0] = old[0];
    out[1] = be((uint32_t)((uint8_t *)s + nstr + sizeof added - (uint8_t *)out));
    out[2] = be((uint32_t)((uint8_t *)first - (uint8_t *)out));
    out[3] = be((uint32_t)((uint8_t *)s - (uint8_t *)out));
    out[4] = be(40);
    out[5] = be(17);
    out[6] = be(16);
    out[7] = old[7];
    out[8] = be(nstr + (uint32_t)sizeof added);
    out[9] = be(size);
    return 0;
}

/* ---- in ---- */

struct gop_info { uint32_t version, width, height, format, mask[4], stride; };
struct gop {
    void *query, *set, *blt;
    struct { uint32_t max, mode; const struct gop_info *info; uint64_t info_size, base, size; } *mode;
};

/* the screen as the firmware left it, if it is plain memory of 32 bits a pixel */
static void screen(struct boot_services *bs, uint32_t *fb)
{
    static const struct guid g_gop = { 0x9042A9DE, 0x23DC, 0x4A38, { 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A } };
    struct gop *g;
    if (bs->locate_protocol(&g_gop, 0, (void **)&g) || !g->mode || !g->mode->base || !g->mode->info)
        return;
    const struct gop_info *in = g->mode->info;
    uint32_t mask[3] = { 0xFF, 0xFF00, 0xFF0000 };      /* format 0: red first; 1: blue first; 2: the masks say */
    if (in->format == 1)
        mask[0] = 0xFF0000, mask[2] = 0xFF;
    else if (in->format == 2)
        for (int i = 0; i < 3; i++)
            mask[i] = in->mask[i];
    if (in->format > 2 || !mask[0] || !mask[1] || !mask[2])
        return;                         /* (no memory a kernel could draw in) */
    uint8_t *c = (uint8_t *)&fb[5];
    for (int i = 0; i < 3; i++) {
        int at = 0, n = 0;
        while (!(mask[i] >> at & 1))
            at++;
        while (at + n < 32 && mask[i] >> (at + n) & 1)
            n++;
        if (n > 8)
            return;
        c[2 * i] = (uint8_t)at;
        c[2 * i + 1] = (uint8_t)n;
    }
    fb[0] = be((uint32_t)(g->mode->base >> 32));
    fb[1] = be((uint32_t)g->mode->base);
    fb[2] = be(in->width);
    fb[3] = be(in->height);
    fb[4] = be(in->stride * 4);
}

void *efi_pages(struct boot_services *bs, uint64_t bytes)
{
    uint64_t at = 0;
    return bs->allocate_pages(0, 2, (bytes + PG - 1) / PG, &at) ? 0 : (void *)at;
}

#ifdef EFI_KERNEL_AT                    /* (asm/layout.h: the kernel runs at one place; efi_enter moves it there from its copy) */
/* all of the place is RAM the firmware gives back */
static int place_free(const struct boot_facts *b, uint64_t len)
{
    uint64_t lo = EFI_KERNEL_AT, hi = lo + len, got = 0;
    for (uint64_t i = 0; i + b->desc_size <= b->map_size; i += b->desc_size) {
        const struct desc *d = (const struct desc *)(b->map + i);
        uint64_t from = d->phys > lo ? d->phys : lo, to = d->phys + d->pages * PG < hi ? d->phys + d->pages * PG : hi;
        int keep;
        if (from < to && is_ram(d, &keep) && !keep)
            got += to - from;
    }
    return got >= len;
}

static int in_place(const void *p, uint64_t n, uint64_t len)
{
    return n && (uint64_t)p < EFI_KERNEL_AT + len && (uint64_t)p + n > EFI_KERNEL_AT;
}
#endif

status efi_entry(void *image, struct system_table *st)
{
    static const struct guid g_image = { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
    static const struct guid g_dtb = { 0xB1B621D5, 0xF19C, 0x41A5, { 0x83, 0x0B, 0xD9, 0x15, 0x2C, 0x69, 0xAA, 0xE0 } };
    static const struct guid g_file2 = { 0x4006C0C1, 0xFCB3, 0x403E, { 0x99, 0x6D, 0x4A, 0x6C, 0x87, 0x24, 0xE0, 0x6D } };
    static const struct guid g_smbios = { 0xF2FD1544, 0x9794, 0x4A2C, { 0x99, 0x2E, 0xE5, 0xBB, 0xCF, 0x20, 0xE3, 0x94 } };
    /* a device path: the vendor's media node Linux named for its initramfs, and the end */
    static const struct { uint8_t type, sub; uint16_t len; struct guid g; uint8_t end[4]; } initrd_path = {
        4, 3, 20, { 0x5568E427, 0x68FC, 0x4F3D, { 0xAC, 0x74, 0xCA, 0x55, 0x52, 0x31, 0xCC, 0x68 } }, { 0x7F, 0xFF, 4, 0 } };
    struct boot_services *bs = st->boot;
    struct loaded_image *li;
    struct boot_facts b;
    memset(&b, 0, sizeof b);

    const uint32_t *tree = 0;
    for (uint64_t i = 0; i < st->ntables; i++)
        if (efi_same(&st->tables[i].g, &g_dtb, sizeof g_dtb))
            tree = st->tables[i].table;
        else if (efi_same(&st->tables[i].g, &g_smbios, sizeof g_smbios))
            b.smbios = (uint64_t)st->tables[i].table;
#ifdef EFI_ACPI_TREE                    /* (asm/layout.h) */
    if (!tree)
        tree = efi_acpi_tree(st);
#endif
    if (!tree) {
        efi_say(st, "rainyday: this firmware gives no device tree this can start with\n");
        return EFI_ERR(UNSUPPORTED);
    }

    if (bs->handle_protocol(image, &g_image, (void **)&li) == 0 && li->options && li->options_size > 2) {
        uint32_t n = li->options_size / 2;
        char *a = efi_pages(bs, n + 1);
        if (a) {
            uint32_t k = 0;
            for (; k < n && li->options[k]; k++)
                a[k] = li->options[k] < 127 ? (char)li->options[k] : '?';
            a[k] = 0;
            b.args = k ? a : 0;
        }
    }

    void *path = (void *)(uintptr_t)&initrd_path, *handle;
    struct load_file *lf;
    if (bs->locate_device_path(&g_file2, &path, &handle) == 0 && bs->handle_protocol(handle, &g_file2, (void **)&lf) == 0) {
        uint64_t size = 0;
        if (lf->load(lf, path, 0, &size, 0) == EFI_ERR(BUFFER_TOO_SMALL) && size) {
            void *at = efi_pages(bs, size);
            if (!at || lf->load(lf, path, 0, &size, at)) {
                efi_say(st, "rainyday: the initramfs could not be loaded\n");
                return EFI_ERR(LOAD_ERROR);
            }
            b.initrd = (uint64_t)at;
            b.initrd_size = size;
        }
    }

    struct time t;                      /* (the clock's chip is often the firmware's alone; zone: minutes, or 2047 none) */
    if (st->runtime->get_time(&t, 0) == 0 && t.year >= 1970)
        b.epoch = days_from_civil_k(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second +
                  (t.zone >= -1440 && t.zone <= 1440 ? t.zone * 60 : 0);

    screen(bs, b.fb);

    uint64_t hart = 0;
#ifdef EFI_BOOT_HART                    /* (asm/layout.h: RISC-V's own protocol tells which one this is) */
    static const struct guid g_hart = { 0xCCD15FEC, 0x6F73, 0x4EEC, { 0x83, 0x95, 0x3E, 0x69, 0xE4, 0xB9, 0x40, 0xBF } };
    struct hart_protocol { uint64_t revision; status (*get)(struct hart_protocol *p, uint64_t *hart); } *hp;
    if (bs->locate_protocol(&g_hart, 0, (void **)&hp) || hp->get(hp, &hart)) {
        efi_say(st, "rainyday: the firmware does not say which hart this is\n");
        return EFI_ERR(UNSUPPORTED);
    }
#endif

    /* the kernel, zeros and all, at a 2 MiB boundary; the tree and the map: room for them to grow */
    uint64_t all = (uint64_t)(_end - _start), file = (uint64_t)(__bss_start - _start);
    uint64_t room = be(tree[1]) + 128 * 1024, map_room = 128 * 1024;
    uint8_t *k = efi_pages(bs, all + (2ULL << 20));
    uint32_t *nt = efi_pages(bs, room);
    uint8_t *map = efi_pages(bs, map_room);
    if (!k || !nt || !map) {
        efi_say(st, "rainyday: not enough memory\n");
        return EFI_ERR(LOAD_ERROR);
    }
    k = (uint8_t *)(((uint64_t)k + (2ULL << 20) - 1) & ~((2ULL << 20) - 1));
    memcpy(k, _start, file);

    b.map = map;
    for (int i = 0; i < 4; i++) {       /* (the map may change until the firmware is told to go) */
        uint64_t size = map_room, key;
        uint32_t version;
        if (bs->get_memory_map(&size, map, &key, &b.desc_size, &version))
            break;
        b.map_size = size;
        if (size / b.desc_size > 1500 || write_tree(tree, nt, &b) < 0)
            break;
#ifdef EFI_KERNEL_AT
        if (!place_free(&b, all) || in_place(k, all, all) || in_place(nt, room, all) || in_place((void *)b.initrd, b.initrd_size, all)) {
            efi_say(st, "rainyday: the firmware keeps the memory this kernel must be in\n");
            break;
        }
#endif
        if (bs->exit_boot_services(image, key) == 0)
            efi_enter(k, nt, file, hart);
    }
    efi_say(st, "rainyday: the firmware did not let go\n");
    return EFI_ERR(LOAD_ERROR);
}
