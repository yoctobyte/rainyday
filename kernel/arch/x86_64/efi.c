/* Rainyday: the UEFI stub. Under UEFI, GRUB keeps the firmware's boot
   services for us (the Multiboot2 header's tags 7 and 9) and enters
   efi_start64 (boot.S) in 64-bit mode, on the firmware's page tables, with
   the kernel image mapped in as well. Here, before anything of the kernel
   runs, the firmware is asked what only it knows:

   - the screen: its Graphics Output Protocol (GOP) lists the modes the
     firmware offers for the display (usually the monitor's native one and
     a few standard sizes); the monitor's EDID (what it says it can show)
     comes with it. video=WxH on the command line sets that mode, if the
     firmware offers it; otherwise the screen stays as the firmware (or
     GRUB) left it.
   - the memory map and the ACPI root pointer, from the firmware itself.

   Then boot services end (ExitBootServices) and boot.S goes on as after
   start32. The structures and offsets are the UEFI specification's
   (2.10): the system table, the boot services table, GOP and its mode
   information, the EDID protocols, the memory descriptor. Firmware
   functions use the Microsoft x64 calling convention: efi_call (boot.S)
   converts. What was found is left in efi_info, which multiboot.c reads
   into struct bootinfo. No output here: the console comes later
   (main.c prints efi_info's notes). */
#include <stdint.h>
#include <asm/layout.h>
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "efi.h"

struct efi_info efi_info;

uint64_t efi_call(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6);

#define EFI_SUCCESS            0
#define EFI_BUFFER_TOO_SMALL   0x8000000000000005ULL

/* the boot services table: offsets of the functions used */
#define BS_GET_MEMORY_MAP      56
#define BS_FREE_POOL           72
#define BS_HANDLE_PROTOCOL     152
#define BS_EXIT_BOOT_SERVICES  232
#define BS_LOCATE_HANDLE_BUFFER 312

/* the system table */
#define ST_BOOT_SERVICES       96
#define ST_NUM_TABLES          104
#define ST_CONFIG_TABLE        112

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

static const struct guid gop_guid = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static const struct guid edid_active_guid = { 0xbd8c1056, 0x9f36, 0x44ec, { 0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86 } };
static const struct guid edid_discovered_guid = { 0x1c0c34f6, 0xd380, 0x41fa, { 0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa } };
static const struct guid conout_guid = { 0xd3b36f2c, 0xd551, 0x11d4, { 0x9a, 0x46, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
static const struct guid acpi20_guid = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
static const struct guid acpi10_guid = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
static const struct guid smbios3_guid = { 0xf2fd1544, 0x9794, 0x4a2c, { 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } };
static const struct guid smbios_guid = { 0xeb9d2d31, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };

static uint64_t bs;                     /* the boot services table */

static uint64_t fn(uint64_t table, int off)
{
    return *(const uint64_t *)(table + (uint64_t)off);
}

static void note(const char *s)
{
    size_t n = strlen(efi_info.notes);
    while (*s && n < sizeof efi_info.notes - 2)
        efi_info.notes[n++] = *s++;
    efi_info.notes[n++] = '\n';
    efi_info.notes[n] = 0;
}

static int same_guid(const void *a, const struct guid *b)
{
    return memcmp(a, b, sizeof *b) == 0;
}

/* ---- the screen ---- */

/* GOP's mode information: version, width, height, pixel format, the
   colour masks (for format 2), pixels per scan line */
struct gop_info {
    uint32_t version, width, height, format;
    uint32_t mask[4];                   /* red, green, blue, reserved */
    uint32_t stride;
};

/* GOP: QueryMode, SetMode, Blt, then its mode: { max_mode, mode, info,
   size_of_info, frame_buffer_base, frame_buffer_size } */
#define GOP_QUERY_MODE 0
#define GOP_SET_MODE   8
#define GOP_MODE       24

static void mask_pos(uint32_t m, uint8_t *pos, uint8_t *size)
{
    uint8_t p = 0, s = 0;
    if (m)
        while (!(m >> p & 1))
            p++;
    while (p + s < 32 && (m >> (p + s) & 1))
        s++;
    *pos = p;
    *size = s;
}

/* what the kernel's screen needs of mode info, from GOP's current mode;
   0: no framebuffer (a mode drawn only by the firmware's Blt) */
static int framebuffer_from(uint64_t gop)
{
    uint64_t mode = fn(gop, GOP_MODE);
    const struct gop_info *in = (const struct gop_info *)fn(mode, 8);
    uint64_t base = *(const uint64_t *)(mode + 24);
    if (!in || !base)
        return 0;
    uint8_t rp, rs, gp, gs, bp, bsz;
    if (in->format == 0) {              /* red, green, blue, reserved: 8 bits each */
        rp = 0; gp = 8; bp = 16;
        rs = gs = bsz = 8;
    } else if (in->format == 1) {       /* blue, green, red, reserved */
        bp = 0; gp = 8; rp = 16;
        rs = gs = bsz = 8;
    } else if (in->format == 2) {       /* by the masks */
        mask_pos(in->mask[0], &rp, &rs);
        mask_pos(in->mask[1], &gp, &gs);
        mask_pos(in->mask[2], &bp, &bsz);
    } else {
        return 0;
    }
    efi_info.fb_addr = base;
    efi_info.fb_width = in->width;
    efi_info.fb_height = in->height;
    efi_info.fb_bpp = 32;               /* (all three formats: 4 bytes a pixel) */
    efi_info.fb_pitch = in->stride * 4;
    efi_info.fb_rpos = rp;
    efi_info.fb_rsize = rs;
    efi_info.fb_gpos = gp;
    efi_info.fb_gsize = gs;
    efi_info.fb_bpos = bp;
    efi_info.fb_bsize = bsz;
    return 1;
}

/* video=WxH (also video=efifb:WxH, a refresh or depth after it ignored) */
static int video_arg(const char *c, uint32_t *w, uint32_t *h)
{
    for (const char *p = c; *p; p++) {
        if ((p != c && p[-1] != ' ') || memcmp(p, "video=", 6) != 0)
            continue;
        const char *q = p + 6;
        if (memcmp(q, "efifb:", 6) == 0)
            q += 6;
        uint32_t a = 0, b = 0;
        while (*q >= '0' && *q <= '9')
            a = a * 10 + (uint32_t)(*q++ - '0');
        if (*q++ != 'x')
            continue;
        while (*q >= '0' && *q <= '9')
            b = b * 10 + (uint32_t)(*q++ - '0');
        if (a && b) {
            *w = a;
            *h = b;
            return 1;
        }
    }
    return 0;
}

static void screen(const char *cmdline)
{
    uint64_t n = 0, handles = 0;
    if (efi_call(fn(bs, BS_LOCATE_HANDLE_BUFFER), 2 /* ByProtocol */, (uint64_t)&gop_guid, 0,
                 (uint64_t)&n, (uint64_t)&handles, 0) != EFI_SUCCESS || !n) {
        note("efi: no graphics output (GOP)");
        return;
    }
    /* the one showing the console, when there are several */
    const uint64_t *h = (const uint64_t *)handles;
    uint64_t handle = h[0], dummy;
    for (uint64_t i = 0; i < n; i++)
        if (efi_call(fn(bs, BS_HANDLE_PROTOCOL), h[i], (uint64_t)&conout_guid, (uint64_t)&dummy, 0, 0, 0) == EFI_SUCCESS) {
            handle = h[i];
            break;
        }
    efi_info.gop_count = (uint32_t)n;
    uint64_t gop = 0;
    efi_call(fn(bs, BS_HANDLE_PROTOCOL), handle, (uint64_t)&gop_guid, (uint64_t)&gop, 0, 0, 0);
    /* the monitor's EDID: as the firmware uses it (active), else as read */
    uint64_t edid = 0;
    if (efi_call(fn(bs, BS_HANDLE_PROTOCOL), handle, (uint64_t)&edid_active_guid, (uint64_t)&edid, 0, 0, 0) != EFI_SUCCESS)
        edid = 0;
    if (!edid || !*(const uint32_t *)edid)
        if (efi_call(fn(bs, BS_HANDLE_PROTOCOL), handle, (uint64_t)&edid_discovered_guid, (uint64_t)&edid, 0, 0, 0) != EFI_SUCCESS)
            edid = 0;
    if (edid && *(const uint32_t *)edid && *(const uint64_t *)(edid + 8)) {
        uint32_t len = *(const uint32_t *)edid;
        if (len > sizeof efi_info.edid)
            len = sizeof efi_info.edid;
        memcpy(efi_info.edid, (const void *)*(const uint64_t *)(edid + 8), len);
        efi_info.edid_len = len;
    }
    efi_call(fn(bs, BS_FREE_POOL), handles, 0, 0, 0, 0, 0);
    if (!gop) {
        note("efi: no graphics output (GOP)");
        return;
    }

    /* the modes it offers (those with a framebuffer) */
    uint64_t mode = fn(gop, GOP_MODE);
    uint32_t max = *(const uint32_t *)mode, cur = *(const uint32_t *)(mode + 4);
    uint32_t want_w = 0, want_h = 0, want = ~0u;
    int asked = video_arg(cmdline, &want_w, &want_h);
    for (uint32_t i = 0; i < max; i++) {
        uint64_t size = 0, info = 0;
        if (efi_call(fn(gop, GOP_QUERY_MODE), gop, i, (uint64_t)&size, (uint64_t)&info, 0, 0) != EFI_SUCCESS || !info)
            continue;
        const struct gop_info *in = (const struct gop_info *)info;
        if (in->format <= 2 && efi_info.nmodes < EFI_MODES) {
            efi_info.modes[efi_info.nmodes].width = in->width;
            efi_info.modes[efi_info.nmodes].height = in->height;
            efi_info.nmodes++;
            if (asked && in->width == want_w && in->height == want_h && want == ~0u)
                want = i;
        }
        efi_call(fn(bs, BS_FREE_POOL), info, 0, 0, 0, 0, 0);
    }
    if (asked) {
        if (want == ~0u)
            note("efi: video=: the firmware does not offer that size; the screen stays as it is");
        else if (want != cur && efi_call(fn(gop, GOP_SET_MODE), gop, want, 0, 0, 0, 0) != EFI_SUCCESS) {
            note("efi: video=: the firmware could not set that size");
            efi_call(fn(gop, GOP_SET_MODE), gop, cur, 0, 0, 0, 0);
        }
    }
    if (!framebuffer_from(gop))
        note("efi: the screen has no framebuffer (drawn by the firmware only)");
}

/* ---- the rest, and the end of boot services ---- */

static void acpi_root(uint64_t st)
{
    uint64_t n = fn(st, ST_NUM_TABLES), t = fn(st, ST_CONFIG_TABLE);
    for (int pass = 0; pass < 2; pass++)       /* ACPI 2.0 and later first */
        for (uint64_t i = 0; i < n; i++) {
            const uint8_t *e = (const uint8_t *)(t + i * 24);      /* { guid, pointer } */
            if (!same_guid(e, pass ? &acpi10_guid : &acpi20_guid))
                continue;
            const uint8_t *r = (const uint8_t *)*(const uint64_t *)(e + 16);
            if (!r || memcmp(r, "RSD PTR ", 8) != 0)
                continue;
            uint32_t len = r[15] >= 2 ? 36 : 20;
            memcpy(efi_info.rsdp, r, len);
            efi_info.rsdp_len = (int)len;
            return;
        }
}

/* the SMBIOS entry point (3.0's first): its bytes, for /sys/firmware/dmi (acpi.c's arch_smbios) */
static void smbios_root(uint64_t st)
{
    uint64_t n = fn(st, ST_NUM_TABLES), t = fn(st, ST_CONFIG_TABLE);
    for (int pass = 0; pass < 2; pass++)
        for (uint64_t i = 0; i < n; i++) {
            const uint8_t *e = (const uint8_t *)(t + i * 24);
            if (!same_guid(e, pass ? &smbios_guid : &smbios3_guid))
                continue;
            const uint8_t *r = (const uint8_t *)*(const uint64_t *)(e + 16);
            if (!r || memcmp(r, pass ? "_SM_" : "_SM3_", pass ? 4 : 5) != 0)
                continue;
            uint32_t len = r[pass ? 5 : 6];
            if (len < (pass ? 31u : 24u) || len > sizeof efi_info.smbios)
                continue;
            memcpy(efi_info.smbios, r, len);
            efi_info.smbios_len = (int)len;
            return;
        }
}

/* the firmware's memory types, as E820's (multiboot.h's boot_region) */
static uint32_t e820_type(uint32_t t)
{
    switch (t) {
    case 1: case 2:                     /* the loader's code and data (GRUB's, ours) */
    case 3: case 4:                     /* boot services' code and data: free once they end */
    case 7:                             /* conventional memory */
        return 1;
    case 9:  return 3;                  /* ACPI tables, reclaimable */
    case 10: return 4;                  /* ACPI non-volatile storage */
    case 8:  return 5;                  /* unusable */
    default: return 2;                  /* reserved, runtime services, devices */
    }
}

static uint8_t map[64 * 1024] __attribute__((aligned(8)));     /* (the firmware's memory map) */

static void memory_map(void)
{
    uint64_t size = efi_info.map_size, desc = efi_info.desc_size;
    efi_info.nmmap = 0;
    for (uint64_t off = 0; off + desc <= size; off += desc) {
        const uint8_t *e = map + off;   /* { type, (pad), physical start, virtual, pages, attributes } */
        uint32_t type = e820_type(*(const uint32_t *)e);
        uint64_t addr = *(const uint64_t *)(e + 8), len = *(const uint64_t *)(e + 24) << 12;
        struct boot_region *last = efi_info.nmmap ? &efi_info.mmap[efi_info.nmmap - 1] : 0;
        if (last && last->type == type && last->addr + last->len == addr) {
            last->len += len;           /* (adjacent, the same type: one region) */
            continue;
        }
        if (efi_info.nmmap >= BOOT_MMAP) {
            efi_info.map_truncated = 1;
            continue;
        }
        efi_info.mmap[efi_info.nmmap].addr = addr;
        efi_info.mmap[efi_info.nmmap].len = len;
        efi_info.mmap[efi_info.nmmap].type = type;
        efi_info.nmmap++;
    }
}

/* the end of boot services: the memory map's key must be the latest, so
   nothing is allocated between; a changed map (EFI_INVALID_PARAMETER)
   is read again */
static int exit_boot_services(uint64_t image)
{
    for (int tries = 0; tries < 8; tries++) {
        uint64_t size = sizeof map, key = 0, desc = 0;
        uint32_t ver = 0;
        if (efi_call(fn(bs, BS_GET_MEMORY_MAP), (uint64_t)&size, (uint64_t)map, (uint64_t)&key,
                     (uint64_t)&desc, (uint64_t)&ver, 0) != EFI_SUCCESS || desc < 40)
            return -1;
        efi_info.map_size = size;
        efi_info.desc_size = desc;
        if (efi_call(fn(bs, BS_EXIT_BOOT_SERVICES), image, key, 0, 0, 0, 0) == EFI_SUCCESS)
            return 0;
    }
    return -1;
}

/* the Multiboot2 information (physical: the firmware maps memory 1:1) */
static const char *mb2_tag(const uint8_t *mbi, uint32_t want, uint32_t *size)
{
    uint32_t total = *(const uint32_t *)mbi;
    for (uint32_t off = 8; off + 8 <= total;) {
        const uint8_t *t = mbi + off;
        uint32_t type = *(const uint32_t *)t, sz = *(const uint32_t *)(t + 4);
        if (type == 0 || sz < 8)
            break;
        if (type == want) {
            if (size)
                *size = sz;
            return (const char *)t;
        }
        off += (sz + 7) & ~7u;
    }
    return 0;
}

/* ---- what the page tables lack ----
   The firmware maps all of its address space 1:1, but GRUB 2.14 enters the
   kernel on tables of its own with the first 4 GB only, and the firmware's
   drivers still run in the calls above (and by their timers): a USB
   controller whose registers lie higher (OVMF's at 0x380000000000, with the
   stick we came from on it) was a page fault in the firmware. So the gate
   for page faults is ours while the stub runs, in a copy of the firmware's
   table: an address no table has is mapped 1:1, the 1 GB around it in 2 MB
   pages (caching is the MTRRs', as in the firmware's own); any other fault
   goes on to the firmware's handler. */
extern uint64_t efi_pml4[512], kernel_delta;
extern char efi_fault[];
uint64_t efi_old_fault;
static uint64_t spare[32][512] __attribute__((aligned(4096)));
static int spares;

#define PT_P    1ULL
#define PT_W    2ULL
#define PT_PS   0x80ULL
#define PT_ADDR 0x000FFFFFFFFFF000ULL

static uint64_t *table_new(uint64_t *entry)
{
    if (spares == (int)(sizeof spare / sizeof spare[0]))
        return 0;
    uint64_t *t = spare[spares++];      /* (zero: the image's bss) */
    *entry = ((uint64_t)t - KERNEL_VMA + kernel_delta) | PT_P | PT_W;
    return t;
}

int efi_map_missing(uint64_t va)
{
    if (va >> 47)
        return 0;                       /* (not one of the firmware's 1:1 addresses) */
    uint64_t *e = &efi_pml4[va >> 39], *t;
    t = *e & PT_P ? (uint64_t *)(*e & PT_ADDR) : table_new(e);
    if (!t)
        return 0;
    e = &t[va >> 30 & 511];
    if (*e & PT_P)
        return 0;                       /* (mapped here: the fault is another) */
    if (!(t = table_new(e)))
        return 0;
    for (uint64_t i = 0, pa = va >> 30 << 30; i < 512; i++, pa += 0x200000)
        t[i] = pa | PT_P | PT_W | PT_PS;
    return 1;
}

static struct { uint16_t limit; uint64_t base; } __attribute__((packed)) efi_idt;  /* the firmware's */

static void catch_faults(void)
{
    static uint64_t gates[512] __attribute__((aligned(16)));
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) idt;
    __asm__ volatile("sidt %0" : "=m"(idt));
    uint64_t size = (uint64_t)idt.limit + 1;
    if (size < 15 * 16 || size > sizeof gates)
        return;
    memcpy(gates, (const void *)idt.base, size);
    uint64_t lo = gates[28], hi = gates[29], f = (uint64_t)efi_fault;
    if (!(lo >> 47 & 1))
        return;                         /* (no gate there to borrow the segment from) */
    efi_old_fault = (lo & 0xFFFF) | (lo >> 48 << 16) | hi << 32;
    gates[28] = (lo & 0x0000FFFFFFFF0000ULL) | (f & 0xFFFF) | (f >> 16 & 0xFFFF) << 48;
    gates[29] = f >> 32;
    efi_idt.limit = idt.limit;
    efi_idt.base = idt.base;
    idt.base = (uint64_t)gates;
    __asm__ volatile("lidt %0" : : "m"(idt));
}

static void faults_back(void)
{
    if (efi_idt.base)
        __asm__ volatile("lidt %0" : : "m"(efi_idt));
}

/* boot.S's efi_start64 calls this, with boot services on; returns with
   them ended (or, when that failed, as they are: efi_info.used = 0) */
void efi_stub(uint64_t mbi_phys)
{
    const uint8_t *mbi = (const uint8_t *)mbi_phys;
    const char *st_tag = mb2_tag(mbi, 12, 0), *img_tag = mb2_tag(mbi, 20, 0), *cmd = mb2_tag(mbi, 1, 0);
    if (!st_tag || !img_tag) {
        note("efi: the loader gave no system table or image handle");
        return;
    }
    uint64_t st = *(const uint64_t *)(st_tag + 8), image = *(const uint64_t *)(img_tag + 8);
    catch_faults();
    bs = fn(st, ST_BOOT_SERVICES);
    screen(cmd ? cmd + 8 : "");
    acpi_root(st);
    smbios_root(st);
    int ended = exit_boot_services(image);
    faults_back();
    if (ended < 0) {
        note("efi: ExitBootServices failed");
        return;
    }
    memory_map();
    efi_info.used = 1;
}
