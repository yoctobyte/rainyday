/* Rainyday: the loader's information, Multiboot (v1), Multiboot2 or PVH, read into
   struct bootinfo before free memory (where the loader left it) is handed
   out. */
#include <stdint.h>
#include "../../multiboot.h"
#include "../../mm.h"
#include "../../lib/string.h"
#include "efi.h"

struct bootinfo boot;

static void set_cmdline(const char *c)
{
    size_t i = 0;
    for (; c[i] && i < sizeof boot.cmdline - 1; i++)
        boot.cmdline[i] = c[i];
    boot.cmdline[i] = 0;
}

static const char *skip_word(const char *c)
{
    while (*c == ' ')
        c++;
    while (*c && *c != ' ')
        c++;
    return c;
}

static void add_region(uint64_t addr, uint64_t len, uint32_t type)
{
    if (boot.nmmap < BOOT_MMAP) {
        boot.mmap[boot.nmmap].addr = addr;
        boot.mmap[boot.nmmap].len = len;
        boot.mmap[boot.nmmap].type = type;
        boot.nmmap++;
    }
}

static void add_module(uint64_t start, uint64_t end)
{
    if (boot.nmods < BOOT_MODS) {
        boot.mods[boot.nmods].start = start;
        boot.mods[boot.nmods].end = end;
        boot.nmods++;
    }
}

static int read_v1(const struct multiboot_info *mbi)
{
    if (!(mbi->flags & MBI_FLAG_MMAP))
        return -1;
    if ((mbi->flags & MBI_FLAG_CMDLINE) && mbi->cmdline)
        set_cmdline(skip_word(P2V(mbi->cmdline)));     /* (the first: the kernel's path) */
    if ((mbi->flags & MBI_FLAG_MODS) && mbi->mods_count) {
        const struct multiboot_module *m = P2V(mbi->mods_addr);
        for (uint32_t i = 0; i < mbi->mods_count; i++)
            add_module(m[i].mod_start, m[i].mod_end);
    }
    const char *p = P2V(mbi->mmap_addr), *end = p + mbi->mmap_length;
    while (p < end) {
        const struct multiboot_mmap_entry *e = (const struct multiboot_mmap_entry *)p;
        add_region(e->addr, e->len, e->type);
        p += e->size + 4;
    }
    return 0;
}

/* Multiboot2: a total size, then 8-aligned tags { type, size, ... } up to
   type 0 */
static int read_v2(const uint8_t *info)
{
    uint32_t total = *(const uint32_t *)info;
    int have_mmap = 0;
    for (uint32_t off = 8; off + 8 <= total;) {
        const uint8_t *t = info + off;
        uint32_t type = *(const uint32_t *)t, size = *(const uint32_t *)(t + 4);
        if (type == 0 || size < 8)
            break;
        switch (type) {
        case 1:                         /* the command line */
            set_cmdline((const char *)t + 8);
            break;
        case 3:                         /* a module: start, end, its string */
            add_module(*(const uint32_t *)(t + 8), *(const uint32_t *)(t + 12));
            break;
        case 6: {                       /* the memory map: entry size, version, entries */
            uint32_t esize = *(const uint32_t *)(t + 8);
            if (esize < 20)
                break;
            for (uint32_t e = 16; e + esize <= size; e += esize)
                add_region(*(const uint64_t *)(t + e), *(const uint64_t *)(t + e + 8),
                           *(const uint32_t *)(t + e + 16));
            have_mmap = 1;
            break;
        }
        case 8:                         /* the framebuffer */
            boot.fb_addr = *(const uint64_t *)(t + 8);
            boot.fb_pitch = *(const uint32_t *)(t + 16);
            boot.fb_width = *(const uint32_t *)(t + 20);
            boot.fb_height = *(const uint32_t *)(t + 24);
            boot.fb_bpp = t[28];
            boot.fb_type = t[29];
            if (boot.fb_type == 1 && size >= 38) {
                boot.fb_rpos = t[32];
                boot.fb_rsize = t[33];
                boot.fb_gpos = t[34];
                boot.fb_gsize = t[35];
                boot.fb_bpos = t[36];
                boot.fb_bsize = t[37];
            }
            break;
        case 11:                        /* the EFI system table: GRUB started us under UEFI */
            boot.efi = boot.efi ? boot.efi : 32;
            break;
        case 12:
            boot.efi = 64;
            break;
        case 14:                        /* the ACPI 1.0 root pointer, copied */
        case 15:                        /* ACPI 2.0 and later (preferred) */
            if (type == 15 || !boot.rsdp_len) {
                uint32_t n = size - 8 < sizeof boot.rsdp ? size - 8 : sizeof boot.rsdp;
                memcpy(boot.rsdp, t + 8, n);
                boot.rsdp_len = (int)n;
            }
            break;
        }
        off += (size + 7) & ~7u;
    }
    return have_mmap ? 0 : -1;
}

/* PVH: struct hvm_start_info (Xen's arch-x86/hvm/start_info.h), version 1
   for its memory map: magic, version, flags, nr_modules, then modlist,
   cmdline and rsdp addresses, then the map's address and entry count.
   Modules: { paddr, size, cmdline, reserved }; map entries: { addr, size,
   type, reserved }, types as E820's (1: RAM). */
static int read_pvh(const uint8_t *si)
{
    if (*(const uint32_t *)si != PVH_BOOT_MAGIC || *(const uint32_t *)(si + 4) < 1)
        return -1;
    uint32_t nmods = *(const uint32_t *)(si + 12);
    uint64_t modlist = *(const uint64_t *)(si + 16), cmdline = *(const uint64_t *)(si + 24);
    uint64_t rsdp = *(const uint64_t *)(si + 32), memmap = *(const uint64_t *)(si + 40);
    uint32_t nmap = *(const uint32_t *)(si + 48);
    if (cmdline)
        set_cmdline(P2V(cmdline));
    for (uint32_t i = 0; modlist && i < nmods; i++) {
        const uint64_t *m = (const uint64_t *)P2V(modlist + 32 * i);
        add_module(m[0], m[0] + m[1]);
    }
    for (uint32_t i = 0; memmap && i < nmap; i++) {
        const uint8_t *e = P2V(memmap + 24 * i);
        add_region(*(const uint64_t *)e, *(const uint64_t *)(e + 8), *(const uint32_t *)(e + 16));
    }
    if (rsdp) {
        const uint8_t *r = P2V(rsdp);
        uint32_t n = r[15] >= 2 ? 36 : 20;      /* (its revision) */
        memcpy(boot.rsdp, r, n);
        boot.rsdp_len = (int)n;
    }
    return nmap ? 0 : -1;
}

/* the UEFI stub's findings (efi.c), which are the firmware's own and
   newer than the loader's: the memory map as boot services ended, the
   screen as the stub left it, the ACPI root pointer */
static int take_efi(void)
{
    boot.efi = 64;
    if (efi_info.nmmap) {
        memcpy(boot.mmap, efi_info.mmap, sizeof boot.mmap);
        boot.nmmap = efi_info.nmmap;
    }
    if (efi_info.fb_addr) {
        boot.fb_addr = efi_info.fb_addr;
        boot.fb_pitch = efi_info.fb_pitch;
        boot.fb_width = efi_info.fb_width;
        boot.fb_height = efi_info.fb_height;
        boot.fb_bpp = efi_info.fb_bpp;
        boot.fb_type = 1;
        boot.fb_rpos = efi_info.fb_rpos;
        boot.fb_rsize = efi_info.fb_rsize;
        boot.fb_gpos = efi_info.fb_gpos;
        boot.fb_gsize = efi_info.fb_gsize;
        boot.fb_bpos = efi_info.fb_bpos;
        boot.fb_bsize = efi_info.fb_bsize;
    }
    boot.nmodes = (int)(efi_info.nmodes < BOOT_MODES ? efi_info.nmodes : BOOT_MODES);
    memcpy(boot.modes, efi_info.modes, (size_t)boot.nmodes * sizeof boot.modes[0]);
    boot.edid_len = efi_info.edid_len < sizeof boot.edid ? efi_info.edid_len : sizeof boot.edid;
    memcpy(boot.edid, efi_info.edid, boot.edid_len);
    if (efi_info.rsdp_len) {
        memcpy(boot.rsdp, efi_info.rsdp, sizeof boot.rsdp);
        boot.rsdp_len = efi_info.rsdp_len;
    }
    return boot.nmmap ? 0 : -1;
}

int boot_read(uint32_t magic, uint64_t info_phys)
{
    memset(&boot, 0, sizeof boot);
    if (magic == PVH_BOOT_MAGIC)
        return read_pvh(P2V(info_phys));
    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        boot.multiboot2 = 1;
        int r = read_v2(P2V(info_phys));
        if (efi_info.used)
            r = take_efi();
        return r;
    }
    if (magic == MULTIBOOT_BOOTLOADER_MAGIC)
        return read_v1(P2V(info_phys));
    return -1;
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
